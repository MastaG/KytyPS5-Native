#include "graphics/picture/adapters/pssr/packetRoute.h"

#if defined(__linux__)
#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>

namespace Picture::Adapters::Pssr {
namespace {
// An image for the log: its form without its address.
std::string Describe(const uint32_t (&words)[8]) {
	const Texture t = Tex(words);
	if (t.IsNull()) return "null";
	char b[192];
	std::snprintf(b, sizeof(b), "{\"fmt\":%u,\"size\":[%u,%u],\"tile\":%u,\"type\":%u,\"levels\":[%u,%u],\"meta\":%u,\"dst\":%u}",
	              static_cast<unsigned>(t.Format()), t.Width5() + 1u, t.Height5() + 1u, static_cast<unsigned>(t.TileMode()), static_cast<unsigned>(t.Type()),
	              static_cast<unsigned>(t.BaseLevel()), static_cast<unsigned>(t.LastLevel()), t.MetaCompress() ? 1u : 0u, t.DstSelXYZW());
	return b;
}
int64_t Milliseconds(double now) {
	return std::max<int64_t>(1, static_cast<int64_t>(now * 1e3)); // (0 means "not now" below)
}
unsigned long long Ull(uint64_t v) {
	return v;
}
} // namespace

const char* Name(Reason reason) {
	switch (reason) {
		case Reason::None: return "gated";
		case Reason::Probe: return "probe";
		case Reason::Requested: return "requested";
		case Reason::Unsafe: return "unsafe";
		case Reason::NoControl: return "no_control";
		case Reason::Session: return "session";
		case Reason::Contract: return "contract";
		case Reason::Own: return "own";
		case Reason::Settings: return "settings";
		case Reason::Unavailable: return "unavailable";
		case Reason::Memory: return "memory";
		case Reason::Starting: return "starting";
		case Reason::Layout: return "layout";
		case Reason::Busy: return "busy";
		case Reason::Pack: return "pack";
		case Reason::Refused: return "refused";
	}
	return "?";
}

Arrival Read(const uint32_t* body, uint32_t dwords, const Place& place, const BaseSession& session) {
	Arrival p;
	p.parsed       = Packet::ParsePacket(body, dwords, &p.r, &p.e, &p.extended);
	p.compute_ring = place.compute_ring;
	Limits limits;
	if (session.own_render_size) limits.render = limits.output; // (a dynamic resolution goes up to the output)
	p.verdict = Assess(p.parsed ? &p.r : nullptr, p.Ext(), place, limits, session);
	p.trouble = p.extended ? UpscalerTrouble(p.r, p.e, p.verdict, session) : "it does not say all that the game gave";
	p.form    = session.on ? session.form : Packet::PacketForm {};
	p.exposed = p.extended && p.form.output_exposed && ExposureTrouble(p.r, p.form) == nullptr;
	return p;
}

void PacketRoute::Unfit::Add(uint64_t number) {
	std::shift_left(last.begin(), last.end(), 1);
	last.back() = number;
	count++;
}

void PacketRoute::BeginsAtCut(Arrival& p, const BaseSession& session) {
	if (!session.Older() || !p.extended || !p.form.jitter_in_motion) return;
	const bool    resets = (p.r.flags & Packet::kReset) != 0;
	const char*   mark   = nullptr;
	uint64_t      count = 0, cuts = 0;
	bool          often = false, since_now = false;
	{
		std::lock_guard lock(mutex_);
		const Before    before = std::exchange(before_, {p.number, resets, {p.e.depth_range[0], p.e.depth_range[1]}});
		// (An offset of 0 has no bit of its own, and is one that may not fit.)
		const bool fits = resets || (p.e.present & Packet::kHasPreviousJitter) == 0 || OffsetIsTheChange(p.r, p.e);
		if (!fits) unfit_.Add(p.number);
		often     = unfit_.Often(p.number);
		since_now = !std::exchange(status_.unfit_often, often) && often;
		if (!fits && !often && Packet::Finite2(p.e.motion_offset) && before.number + 1 == p.number) mark = CutMark(p.r, p.e, before.reset, before.depth_range);
		if (mark != nullptr) unfit_.cuts++;
		count = unfit_.count, cuts = unfit_.cuts;
	}
	if (since_now && tell_often_()) {
		LogJson("{\"event\":\"pssr_offsets_unfit\",\"seq\":%llu,\"more_than\":%u,\"in_packets\":%llu,\"unfit\":%llu,\"cuts\":%llu}", Ull(p.number), static_cast<unsigned>(kUnfitMost),
		        Ull(kUnfitWindow), Ull(count), Ull(cuts));
	}
	if (mark == nullptr) return;
	p.r.flags |= Packet::kReset;
	p.trouble  = UpscalerTrouble(p.r, p.e, p.verdict, session);
	if (tell_cut_() || cuts % 100 == 0) {
		LogJson("{\"event\":\"pssr_cut\",\"seq\":%llu,\"cuts\":%llu,\"by\":\"%s\",\"jitter\":[%.5f,%.5f],\"previous_jitter\":[%.5f,%.5f],\"motion_offset\":[%.5f,%.5f]}", Ull(p.number),
		        Ull(cuts), mark, p.r.jitter[0], p.r.jitter[1], p.e.previous_jitter[0], p.e.previous_jitter[1], p.e.motion_offset[0], p.e.motion_offset[1]);
	}
}

uint64_t PacketRoute::Cuts() const {
	std::lock_guard lock(mutex_);
	return unfit_.cuts;
}

void PacketRoute::ProjectionSeen(const float (&projection)[16]) {
	std::lock_guard lock(mutex_);
	std::copy(std::begin(projection), std::end(projection), projection_);
	projection_new_ = true;
}

float PacketRoute::FieldOfView(const Arrival& packet, bool wanted) {
	LogLater        say;
	std::lock_guard lock(mutex_);
	if (!std::exchange(projection_new_, false) || !wanted) return 0;
	Upscale::CameraPlanes camera;
	const bool            matched = MatchProjection(packet.r, packet.e, projection_, &camera);
	const uint64_t        n       = matched ? ++matched_ : ++missed_;
	if (n <= 2 || (matched_ + missed_) % 1800 == 0) {
		say("{\"event\":\"pssr_live_fov\",\"matched\":%d,\"fov\":%.6g,\"near\":%.6g,\"far\":%.6g,\"matches\":%llu,\"misses\":%llu}", matched ? 1 : 0,
		    camera.fov_y, camera.near_plane, camera.far_plane, Ull(matched_), Ull(missed_));
	}
	return matched ? camera.fov_y : 0;
}

void PacketRoute::NoteColourWay(const Arrival& packet, const CapturedFrame& s, const char* why_not_compressed) {
	if (why_not_compressed != nullptr && tell_not_compressed_()) {
		LogJson("{\"event\":\"pssr_tonemap_bridge\",\"active\":0,\"reason\":\"%s\",\"exposure\":%s}", why_not_compressed, Describe(packet.r.exposure).c_str());
	}
	{
		std::lock_guard lock(mutex_);
		if (std::exchange(told_pack_, static_cast<int>(s.pssr_pack)) == static_cast<int>(s.pssr_pack)) return;
	}
	LogJson("{\"event\":\"pssr_pack\",\"cb_sil\":%d,\"tonemap_bridge\":%d,\"flags\":%u}", (s.pssr_pack & kPackCbSil) != 0 ? 1 : 0,
	        (s.pssr_pack & kPackTonemap) != 0 ? 1 : 0, s.pssr_flags);
}

PacketRoute::Step PacketRoute::Follow(const Arrival& packet, double now, To to, bool any_size) const {
	std::lock_guard lock(mutex_);
	const Last&     last = last_[static_cast<size_t>(to)];
	Step            step;
	step.to         = {packet.number, packet.r.context, packet.r.width, packet.r.height, now};
	step.generation = packet.e.context_generation;
	History before  = last.packet;
	if (any_size) before.width = step.to.width, before.height = step.to.height;
	step.reset      = before.Reset(step.to, (packet.r.flags & Packet::kReset) != 0 || step.generation != last.generation);
	step.frame_ms   = last.packet.FrameMs(now);
	return step;
}

void PacketRoute::HandedOver(const Step& step, To to) {
	std::lock_guard lock(mutex_);
	last_[static_cast<size_t>(to)] = {step.to, step.generation};
}

PacketRoute::State PacketRoute::All() const {
	std::lock_guard lock(mutex_);
	return {seen_.load(), plain_.load(), unwritten_.load(), upscaled_.load(), last_, projection_new_, status_, unwritten_since_ms_, before_, unfit_};
}
void PacketRoute::PutBack(const State& state) {
	std::lock_guard lock(mutex_);
	seen_               = state.seen;
	plain_              = state.plain;
	unwritten_          = state.unwritten;
	upscaled_           = state.upscaled;
	last_               = state.last;

	projection_new_     = projection_new_ || state.projection_new;
	status_             = state.status;
	unwritten_since_ms_ = state.unwritten_since_ms;
	before_             = state.before;
	unfit_              = state.unfit;
}

void PacketRoute::RenderLines::See(uint32_t lines) {
	constexpr int  kPackets = 300;
	const uint32_t largest  = Largest();
	held_                   = lines == last_ ? std::min(held_ + 1, kHeld + 1) : 1;
	if (last_ != 0 && lines != last_) changes_ = std::min(changes_ + 1, kVaries);
	last_ = lines;
	if (held_ == kHeld) {
		now_ = before_ = 0, count_ = 0;
	} else if (count_ == kPackets) {
		before_ = std::exchange(now_, 0), count_ = 0;
	}
	now_ = std::max(now_, lines);
	count_++;
	below_ = (below_ && Largest() == largest) || lines < Largest();
}

void PacketRoute::Done(const Arrival& packet, Outcome outcome, Reason reason, Mode mode, double now) {
	if (outcome != Outcome::None && written_ != nullptr) written_(packet.r.output);
	std::unique_lock lock(mutex_);
	if (outcome == Outcome::Upscaled) {
		upscaled_.fetch_add(1);
		status_.plain_since_ms = 0;
	} else if (outcome == Outcome::Plain) {
		plain_.fetch_add(1);
		if (reason != Reason::Requested) { // (asked for: nothing to explain)
			status_.plain_reason = Name(reason);
			if (status_.plain_since_ms == 0) status_.plain_since_ms = Milliseconds(now);
		}
	}
	if (outcome == Outcome::None) {
		unwritten_.fetch_add(1);
		if (unwritten_since_ms_ == 0) unwritten_since_ms_ = Milliseconds(now);
		status_.unwritten_ms = Milliseconds(now) - unwritten_since_ms_;
	} else {
		unwritten_since_ms_  = 0;
		status_.unwritten_ms = 0;
		status_.render.See(packet.r.height);
	}
	const bool logged = gate_.Take(Kind(packet.r, packet.Ext(), packet.verdict) ^ (static_cast<uint64_t>(outcome) << 62u));
	lock.unlock(); // (the line is long and goes to a file)
	if (logged) Log(packet, outcome, reason, mode);
}

PacketRoute::Status PacketRoute::Now() const {
	std::lock_guard lock(mutex_);
	return status_;
}

void PacketRoute::Log(const Arrival& packet, Outcome outcome, Reason reason, Mode mode) const {
	const auto& r = packet.r;
	const auto& e = packet.e;
	LogJson("{\"event\":\"pssr_packet\",\"mode\":\"%s\",\"seq\":%llu,\"version\":%d,\"source\":%u,\"ring\":\"%s\",\"render\":[%u,%u],"
	        "\"rect\":[%u,%u],\"flags\":%u,\"title_flags\":%u,\"present\":%u,\"issues\":%u,\"jitter\":[%.5f,%.5f],"
	        "\"motion_scale\":[%.5g,%.5g],\"pre_exposure\":%.6g,\"depth_range\":[%.6g,%.6g],\"motion_offset\":[%.5g,%.5g],"
	        "\"motion_gamma\":%.5g,\"sharpness\":%.5g,\"particle_bits\":%u,\"encoding\":%u,\"color_space\":%u,\"context\":[%u,%u],"
	        "\"context_generation\":%u,\"output\":%s,\"color\":%s,\"depth\":%s,\"motion\":%s,\"exposure\":%s,\"previous_depth\":%s,"
	        "\"particle_mask\":%s,\"mask_left_out\":%d,\"output_exposed\":%d,\"linear_refusals\":%u,\"temporal_refusals\":%u,\"hlx_contract\":%d,\"trouble\":\"%s\",\"action\":\"%s\",\"reason\":\"%s\","
	        "\"counts\":{\"hlx\":%llu,\"linear\":%llu,\"refused\":%llu,\"cuts\":%llu}}",
	        ModeName(mode), Ull(packet.number), packet.extended ? 2 : 1, e.source, packet.compute_ring ? "compute" : "gfx", r.width, r.height, r.x, r.y, r.flags,
	        e.title_flags, e.present, e.issues, r.jitter[0], r.jitter[1], r.motion_scale[0], r.motion_scale[1], r.pre_exposure, e.depth_range[0],
	        e.depth_range[1], e.motion_offset[0], e.motion_offset[1], e.motion_gamma, e.sharpness, e.particle_bits, e.encoding, e.color_space, e.context_width,
	        e.context_height, e.context_generation, Describe(r.output).c_str(), Describe(r.input).c_str(), Describe(r.depth).c_str(), Describe(r.motion).c_str(),
	        Describe(r.exposure).c_str(), Describe(e.previous_depth).c_str(), Describe(e.particle_mask).c_str(),
	        (e.present & Packet::kHasParticleMask) != 0 && packet.form.mask_left_out ? 1 : 0, packet.exposed ? 1 : 0, packet.verdict.linear, packet.verdict.temporal,
	        packet.trouble == nullptr ? 1 : 0, packet.trouble != nullptr ? packet.trouble : "",
	        outcome == Outcome::Upscaled ? "hlx" : outcome == Outcome::Plain ? "linear" : "none", Name(outcome == Outcome::Upscaled ? Reason::None : reason),
	        Ull(static_cast<uint64_t>(upscaled_.load())), Ull(plain_.load()), Ull(unwritten_.load()), Ull(Cuts()));
}

} // namespace Picture::Adapters::Pssr
#endif
