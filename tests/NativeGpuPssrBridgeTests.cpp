// PSSR packets on the native path (picture/adapters/pssr/packetCheck.h) and the base console's way to them (loader/pssrUnlock.h): which packets
// plain scaling and an upscaler take, and how often a packet is logged. Pure, so it runs everywhere. The reference packet is the one that
// PPSA38500 01.002.001's Pro console path would send at a 1080p render size (its static stores: output 4K, colour/depth/motion slots filled,
// no particle mask, flags 1) with the image formats libPsml requires (11_11_10 float output, standard 256B).
#include "graphics/picture/adapters/pssr/packetCheck.h"
#include "loader/pssrUnlockFile.h"
#include "loader/renderResolution.h"
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <array>
#include <cmath>
#include <initializer_list>

using namespace Picture::Adapters::Pssr;
namespace Pssr = Libs::Graphics::Pssr;

namespace {

int g_checks = 0;
void Check(bool value, const char* message) {
	++g_checks;
	if (!value) {
		std::fprintf(stderr, "NativeGpuPssrBridgeTests: failed: %s\n", message);
		std::abort();
	}
}

constexpr uint32_t kRgba16f = 71, kR11g11b10f = 36, kR32f = 22, kRg16f = 29, kRgba8 = 10, kR8 = 1;

void SetTexture(uint32_t (&t)[8], uint32_t w, uint32_t h, uint32_t format, uint64_t address, uint32_t tile = 1) {
	std::memset(t, 0, sizeof(t));
	t[0] = static_cast<uint32_t>(address >> 8u);
	t[1] = static_cast<uint32_t>(address >> 40u) | (((w - 1u) & 3u) << 30u) | (format << 20u);
	t[2] = ((w - 1u) >> 2u) | ((h - 1u) << 14u);
	t[3] = (9u << 28u) | (tile << 20u) | 0xfacu; // 2D, X Y Z W in order
}

struct Packet {
	Pssr::Request   r {};
	Pssr::Extension e {};
};
Packet Ppsa38500At1080() {
	Packet p;
	SetTexture(p.r.output, 3840, 2160, kR11g11b10f, 0x100000000ull);
	SetTexture(p.r.input, 2560, 1440, kRgba16f, 0x200000000ull, 27);
	SetTexture(p.r.depth, 2560, 1440, kR32f, 0x300000000ull, 27);
	SetTexture(p.r.motion, 2560, 1440, kRg16f, 0x400000000ull, 27);
	p.r.width        = 1920;
	p.r.height       = 1080;
	p.r.flags        = Pssr::kReverseDepth;
	p.r.pre_exposure = 1.0f;
	p.r.motion_scale[0] = p.r.motion_scale[1] = 1;
	p.r.context = 42;
	p.e.context_width = 3840;
	p.e.context_height = 2160;
	p.e.title_flags = p.r.flags;
	p.e.magic        = Pssr::ExtensionMagic;
	p.e.dwords       = Pssr::ExtensionDwords;
	p.e.source       = static_cast<uint32_t>(Pssr::Source::Mfsr2);
	p.e.present      = Pssr::kHasColorSpace;
	return p;
}
// The loader's session as picture/run/pssrRoute.cpp hands it on.
BaseSession Session() {
	const auto* u = Loader::PssrUnlock::Active();
	if (u == nullptr) return {};
	return {.on = true, .own_render_size = Loader::PssrUnlock::DynamicInputs(), .output = {u->title->output_w, u->title->output_h},
	        .render_size_ok = Loader::PssrUnlock::SessionRenderSizeOk, .form = u->title->form};
}
Verdict Assess(bool parsed, const Request& r, const Extension* e, bool compute, bool cond, bool barrier, bool base = false) {
	BaseSession session = Session();
	session.on          = base;
	return Assess(parsed ? &r : nullptr, e, {compute, cond, barrier}, {}, session);
}
Verdict AssessGpu(const Packet& p, bool ext = true) { return Assess(true, p.r, ext ? &p.e : nullptr, false, false, true); }

void TestReference() {
	const Packet p = Ppsa38500At1080();
	const Verdict v = AssessGpu(p);
	Check(v.linear == 0, "the PPSA38500 reference packet passes the linear checks");
	Check(v.temporal == 0, "and has every input a temporal bridge needs");
	Check(v.LinearReady() && v.TemporalReady(), "ready either way");
	Check(AssessGpu(p, false).temporal == kNoExtension, "a version 1 packet: only the extension is unknown");
	Check(AssessGpu(p, false).LinearReady(), "a version 1 packet still takes the linear path");
	Packet q = p;
	q.r.width  = 2560;
	q.r.height = 1440;
	Check(AssessGpu(q).LinearReady(), "1440p render (the cap) is in scope");
}

void TestLinearRefusals() {
	const auto refused = [](const Packet& p, uint32_t bit, const char* what, bool compute = false, bool cond = false, bool barrier = true) {
		const Verdict v = Assess(true, p.r, &p.e, compute, cond, barrier);
		Check((v.linear & bit) != 0, what);
		Check(!v.LinearReady() && !v.TemporalReady(), what);
	};
	const Packet base = Ppsa38500At1080();
	refused(base, kComputeRing, "compute ring", true);
	refused(base, kInCondExec, "inside COND_EXEC", false, true);
	refused(base, kNoBarrier, "no fence for the barrier", false, false, false);
	Packet p = base;
	SetTexture(p.r.output, 3840, 2160, kRgba16f, 0x100000000ull);
	refused(p, kOutputFormat, "output not 11_11_10 float");
	p = base;
	SetTexture(p.r.output, 3840, 2160, kR11g11b10f, 0x100000000ull, 27);
	refused(p, kOutputTiling, "output not standard 256B");
	p = base;
	p.r.output[6] |= 1u << 21u;
	refused(p, kOutputCompressed, "DCC on the output");
	p.r.output[6] |= 1u << 20u;
	Check((Assess(true, p.r, &p.e, false, false, true).linear & kOutputCompressed) == 0, "DCC that a shader's writes keep right");
	p = base;
	p.r.output[3] = (p.r.output[3] & ~0xfffu) | 0xc6eu; // Z Y X W: BGR order
	refused(p, kOutputSwizzle, "output channels not in order");
	p = base;
	p.r.output[3] |= 1u << 16u; // last level 1
	refused(p, kOutputNot2D, "output with two levels");
	p = base;
	std::memset(p.r.output, 0, sizeof(p.r.output));
	refused(p, kOutputNot2D, "null output");
	p = base;
	SetTexture(p.r.input, 2560, 1440, kRgba8, 0x200000000ull, 27);
	refused(p, kColorFormat, "colour not a PSSR colour format");
	p = base;
	p.r.input[3] = (p.r.input[3] & ~(0xfu << 28u)) | (10u << 28u); // 3D
	refused(p, kColorNot2D, "3D colour");
	p = base;
	p.r.input[3] |= (1u << 12u) | (1u << 16u); // base level 1 of two
	refused(p, kColorNot2D, "a selected colour mip (scale4 normalises by level 0)");
	p = base;
	p.r.x = 8;
	refused(p, kRenderRect, "render rectangle not at the origin");
	p = base;
	p.r.width = 2561;
	refused(p, kRenderRect, "render rectangle wider than the colour image");
	p = base;
	p.r.height = 0;
	refused(p, kRenderRect, "empty render rectangle");
	p = base;
	SetTexture(p.r.input, 3840, 2160, kRgba16f, 0x100000000ull, 27);
	refused(p, kAliasing, "colour at the output's address");
	p = base;
	SetTexture(p.r.input, 2944, 1656, kRgba16f, 0x200000000ull, 27);
	p.r.width  = 2944;
	p.r.height = 1656;
	refused(p, kRenderTooLarge, "1656p render: above the PPSA38500 memory cap");
	p = base;
	SetTexture(p.r.output, 7680, 4320, kR11g11b10f, 0x100000000ull);
	refused(p, kOutputTooLarge, "8K output");
	const Verdict s = Assess(false, base.r, &base.e, false, false, true);
	Check(s.linear == kShortPacket && !s.LinearReady(), "no Request: nothing else is judged");
	// Every bit alone blocks the path (the readiness test is the whole word).
	for (uint32_t bit = 1; bit <= kOutputTooLarge; bit <<= 1u) {
		Verdict v;
		v.linear = bit;
		Check(!v.LinearReady() && !v.TemporalReady(), "any linear bit blocks");
	}
}

void TestTemporalReport() {
	const Packet base = Ppsa38500At1080();
	const auto only = [](const Packet& p, uint32_t bits, const char* what) {
		const Verdict v = AssessGpu(p);
		Check(v.linear == 0, what); // the spatial path is unaffected
		Check(v.temporal == bits, what);
		Check(v.LinearReady() && !v.TemporalReady(), what);
	};
	Packet p = base;
	p.r.flags |= Pssr::kSpatialOnly;
	only(p, kSpatialOnly, "spatial-only flag");
	p = base;
	std::memset(p.r.depth, 0, sizeof(p.r.depth));
	only(p, kNoDepth, "no depth");
	p = base;
	std::memset(p.r.motion, 0, sizeof(p.r.motion));
	only(p, kNoMotion, "no motion");
	p = base;
	SetTexture(p.r.motion, 2560, 1440, kRgba16f, 0x400000000ull, 27);
	only(p, kMotionFormat, "four-channel motion");
	p = base;
	SetTexture(p.r.depth, 2560, 1440, kR8, 0x300000000ull, 27);
	only(p, kDepthFormat, "8-bit depth");
	p = base;
	SetTexture(p.r.depth, 1280, 720, kR32f, 0x300000000ull, 27);
	only(p, kDepthUnusable, "depth short of the render rectangle");
	p = base;
	p.e.issues = Pssr::kMotionInvalid;
	only(p, kMotionUnusable, "motion flagged by the library");
	p = base;
	p.e.present |= Pssr::kHasParticleMask;
	only(p, kOptionalUnused, "a particle mask nothing may take yet");
	p = base;
	p.e.present |= Pssr::kHasPreviousDepth;
	only(p, kOptionalUnused, "a previous depth nothing may take yet");
	p = base;
	SetTexture(p.r.output, 2560, 1440, kR11g11b10f, 0x100000000ull);
	only(p, kOutputSize, "a 1440p output: only for a title that sets its render size itself");
}

void TestUpscalerContract() {
	namespace T = Picture::Upscale;
	auto usable = [](const Packet& p) { return UpscalerContract(p.r, p.e, AssessGpu(p)); };
	Packet p = Ppsa38500At1080();
	Check(usable(p) && UpscalerFlags(p.r, false) == 0x49, "HDR, inverted, dynamic, finite, no implicit auto exposure");
	p.r.flags |= Pssr::kReset | Pssr::kAutoExposure;
	p.e.title_flags |= Pssr::kAutoExposure;
	Check(usable(p) && UpscalerFlags(p.r, false) == 0x69, "auto exposure requested, reset is per frame");
	p.r.jitter[0] = -0.5f;
	p.r.motion_scale[1] = -1080;
	Check(usable(p), "signed scale and limiting jitter");
	p.r.jitter[0] = NAN;
	Check(!usable(p), "invalid phase");
	p = Ppsa38500At1080();
	p.r.pre_exposure = 0;
	Check(!usable(p), "not a pre-exposure");
	p = Ppsa38500At1080();
	p.e.motion_offset[1] = 0.1f;
	Check(!usable(p), "no motion bias mapping");
	p = Ppsa38500At1080();
	p.e.context_width = 1920;
	Check(!usable(p), "owner size mismatch");
	p = Ppsa38500At1080();
	p.e.source = 1;
	Check(!usable(p), "wrong library");
	p = Ppsa38500At1080();
	p.r.motion[0] = p.r.output[0];
	Check(!usable(p), "motion aliases output");
	p = Ppsa38500At1080();
	p.r.depth[3] ^= 1;
	Check(!usable(p), "depth X swizzle");
	p = Ppsa38500At1080();
	p.e.present |= Pssr::kHasParticleMask;
	Check(!usable(p), "unknown optional mask semantics");
	p = Ppsa38500At1080();
	SetTexture(p.r.depth, 1920, 1080, static_cast<uint32_t>(Prospero::BufferFormat::k16UNorm), 0x300000000ull);
	SetTexture(p.r.motion, 1920, 1080, static_cast<uint32_t>(Prospero::BufferFormat::k32_32Float), 0x400000000ull);
	Check(usable(p), "convert through original typed views");
	Check(T::DisplayFlags(0x79, true) == 0x158 && T::DisplayFlags(0x179, false) == 0x58,
	      "SDR drops HDR and auto exposure, perceptual for FSR only");
	p = Ppsa38500At1080();
	auto views = [&] { return Picture::Adapters::ExactViews({71, 22, 29, 71}, Tex(p.r.input), Tex(p.r.depth), Tex(p.r.motion), Tex(p.r.output), {2560, 1440}); };
	Check(!views(), "TAA does not write R11");
	SetTexture(p.r.output, 2560, 1440, kRgba16f, 0x100000000ull);
	Check(views(), "native TAA views");
	p.r.motion[3] ^= 8u;
	Check(!views(), "motion swizzle");
	const Picture::Adapters::History h {1, 4, 1920, 1080, 2.0}, next {2, 4, 1920, 1080, 2.033};
	Check(Picture::Adapters::History{}.Reset(h, false) && !h.Reset(next, false) && h.Reset(next, true), "start, track and explicit reset");
	Check(h.Reset({3,4,1920,1080,2.033}, false) && h.Reset({2,5,1920,1080,2.033}, false), "gap or new owner");
	Check(h.Reset({2,4,2560,1440,2.033}, false) && h.Reset({2,4,1920,1080,2.5}, false), "resize or pause");
	Check(std::fabs(h.FrameMs(next.time) - 33.0) < .001, "elapsed milliseconds");
}

void TestModeAndLogGate() {
	Check(std::strcmp(ModeName(Mode::Linear), "linear") == 0, "mode name");

	LogGate g;
	int logged = 0;
	for (int i = 0; i < 900; i++) logged += g.Take(42) ? 1 : 0;
	Check(logged == 8 + 3, "same kind: the first 8, then the 300th, 600th and 900th");
	Check(g.Take(42) == false, "901st: not logged");
	Check(g.Take(43) == true, "a new kind is logged at once");
	Check(g.Take(43) == false, "and not again");
	const Packet p = Ppsa38500At1080();
	Packet q = p;
	q.r.flags |= Pssr::kReset;
	Check(Kind(p.r, &p.e, AssessGpu(p)) == Kind(q.r, &q.e, AssessGpu(q)), "a reset does not make a new kind");
	q.r.width = 1280;
	Check(Kind(p.r, &p.e, AssessGpu(p)) != Kind(q.r, &q.e, AssessGpu(q)), "a new render size does");
}


// The files of those executables (loader/pssrUnlockFile.h): every shipped one can be used and is found by its name; with any one field missing or
// of another kind none is, and the reason names the field.
void TestPssrFiles() {
	namespace U = Loader::PssrUnlock;
	using Json  = nlohmann::json;
	int seen    = 0;
	for (const auto& e: std::filesystem::directory_iterator(KYTY_TITLE_PROFILES)) {
		const std::string name = e.path().filename().string();
		if (!name.ends_with(".pssr.json")) continue;
		seen++;
		const auto entry = U::ReadEntry(e.path());
		if (entry.title == nullptr) std::fprintf(stderr, "%s: %s\n", name.c_str(), entry.problem.c_str());
		Check(entry.title != nullptr && entry.problem.empty() && name == entry.title->title_id + "-" + entry.title->app_ver + ".pssr.json", "a shipped file");
		Check(U::Find(entry.title->title_id.c_str(), entry.title->app_ver.c_str()) != nullptr, "is found");
		if (entry.title != nullptr && entry.title->min_render_h > static_cast<uint32_t>(std::ranges::min(RenderResolution::kFixedHeights))) {
			std::fprintf(stderr, "%s: PSSR runs from %u lines on\n", name.c_str(), entry.title->min_render_h);
			Check(false, "PSSR runs at the smallest size that the Render resolution rows offer");
		}

		const std::string path = std::filesystem::temp_directory_path() / ("kyty-pssr-" + std::to_string(getpid()) + ".json");
		std::ifstream     in(e.path());
		const Json        good = Json::parse(in, nullptr, false);
		const auto        read = [&](const Json& doc) {
            std::ofstream(path) << doc.dump();
            return U::ReadEntry(path);
		};
		Check(read(good).title != nullptr, "the same, written again");
		for (const auto& [key, value]: good.items()) {
			if (key == "note" || key == "jitter_order_note" || key == "output_exposed") continue; // (the last: looked at below)
			if (key == "interface" || key == "inputs" || key == "held_back_mib" || key == "display_mirror_x") { // (may be missing; not wrong)
				Json without = good, other = good;
				without.erase(key);
				other[key] = true;
				Check(read(without).title != nullptr && read(other).title == nullptr && !read(other).problem.empty(), key.c_str());
				if (key == "inputs" || key == "display_mirror_x") {
					for (const auto& [inner, _]: value.items()) {
						other = good, other[key][inner] = "something else";
						Check(read(other).title == nullptr && read(other).problem.find("\"" + inner + "\"") != std::string::npos, inner.c_str());
					}
				}
				continue;
			}
			if (key == "jitter_order") { // (may be missing; not wrong)
				Json without = good, other = good;
				without.erase(key);
				other[key][0]["to"] = "90";
				Check(read(without).title != nullptr && read(without).title->jitter_order.empty() && read(other).title == nullptr, "a jitter order");
				continue;
			}
			Json without = good, other = good;
			without.erase(key);
			other[key] = value.is_boolean() ? Json(1) : Json(true);
			if (key == "auto_exposure" || key == "vr") without = other; // (may be missing)
			for (const auto& bad: {read(without), read(other)}) Check(bad.title == nullptr && !bad.problem.empty(), key.c_str());
			if (!value.is_object()) continue;
			for (const auto& [inner, _]: value.items()) {
				Json less = good;
				less[key].erase(inner);
				if (inner == "size_kib") continue; // (may be missing; looked at below)
				if (inner == "memory_type") { // (another title's)
					Check(read(less).title != nullptr && read(less).title->memory_type == 11, "the usual kind of memory");
					less[key][inner] = 16;
					Check(read(less).title == nullptr, "no kind of memory");
					continue;
				}
				if (key == "blocks" && inner == "table") { // (may be missing)
					Check(read(less).title != nullptr, "blocks without a table");
					continue;
				}
				const auto bad = read(less);
				Check(bad.title == nullptr && bad.problem.find("\"" + inner + "\"") != std::string::npos, inner.c_str());
			}
		}
		Json out           = good; // an address outside the code, a patch of another length
		const Json size = good["code_bytes"].is_array() ? good["code_bytes"][0] : good["code_bytes"];
		out["unchanged"][0]["at"] = size;
		Check(read(out).title == nullptr, "outside the code");
		// Several executables of one version: an address has to be in the code of each.
		out = good, out["code_bytes"] = {size, 0xfffffff0u};
		Check(read(out).title != nullptr && read(out).title->code_sizes.size() == 2 && read(out).title->code_sizes[1] == 0xfffffff0u, "another executable, with more code");
		out["code_bytes"][1] = 0x1000;
		Check(read(out).title == nullptr, "one that is too short for the places");
		for (const Json& wrong: {Json::array(), Json {size, "x"}, Json(std::vector<Json>(9, size))}) {
			out["code_bytes"] = wrong;
			Check(read(out).title == nullptr && read(out).problem.find("\"code_bytes\"") != std::string::npos, "no list of sizes");
		}
		// Any number of blocks, none at all too; but not more than the title has places for, where its file says how many.
		out = good, out["blocks"]["shared"] = out["blocks"]["context"] = 0;
		Check(read(out).title != nullptr && read(out).title->shared_blocks == 0, "no blocks");
		out["blocks"]["table"] = 67, out["blocks"]["shared"] = 66, out["blocks"]["context"] = 1;
		Check(read(out).title != nullptr, "as many as the table holds");
		out["blocks"]["context"] = 2;
		Check(read(out).title == nullptr && read(out).problem.find("\"table\"") != std::string::npos, "one more than the table holds");
		out["blocks"]["table"] = true;
		Check(read(out).title == nullptr, "a table that is no number");
		out = good, out["auto_exposure"] = true;
		Check(read(out).title != nullptr && read(out).title->auto_exposure, "metering by itself");
		out.erase("auto_exposure");
		out["output_exposed"] = 1;
		Check(read(out).title == nullptr, "an exposed output that is neither true nor false");
		out["output_exposed"] = true;
		Check(read(out).title != nullptr && read(out).title->form.output_exposed, "an exposed output");
		out.erase("output_exposed");
		Check(read(out).title != nullptr && !read(out).title->form.output_exposed, "which need not be there");
		out["blocks"].erase("size_kib");
		Check(read(out).title != nullptr && read(out).title->block_bytes == U::kBlock, "blocks of the console's size");
		for (const int kib: {32, 96, 4096}) {
			out["blocks"]["size_kib"] = kib;
			Check(read(out).title == nullptr && read(out).problem.find("\"size_kib\"") != std::string::npos, "a size that no block can have");
		}
		out["blocks"]["size_kib"] = 128;
		Check(read(out).title != nullptr && read(out).title->block_bytes == 128 * 1024, "smaller blocks");
		out["blocks"] = good["blocks"];
		Check(read(out).title != nullptr && !read(out).title->auto_exposure, "which need not be there");
		out = good, out["vr"] = false;
		Check(read(out).title != nullptr && read(out).title->headset_without_pssr, "no PSSR for a VR headset");
		out["vr"] = true;
		Check(read(out).title != nullptr && !read(out).title->headset_without_pssr, "for one as well");
		if (good.contains("patches")) {
			out = good, out["patches"][0]["to"] = "90";
			Check(read(out).title == nullptr, "a patch longer than what it replaces");
			// A render scale in the title's code
			if (!good.contains("scale_code")) out = good, out["render_size"] = "scale_code", out["render_lines"] = {{"min", 720}, {"max", 2160}, {"default", 1440}, {"step", 72}, {"scale_of", 2160}};
			else out = good;
			const std::vector<uint8_t> shipped {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13};
			std::string                sum;
			for (const uint8_t byte: Common::Sha256(shipped)) {
				char two[3];
				std::snprintf(two, sizeof(two), "%02x", byte);
				sum += two;
			}
			using Json        = nlohmann::json;
			out["scale_code"] = {{"at", "0x1000"}, {"bytes", 13}, {"sha256", sum}, {"scale_at", {2, 6}}};
			out["scale_code"]["writes"] = Json::array({Json {{"at", 0}, {"to", "48b80000000000000000"}}, Json {{"at", 12}, {"to", "90"}}});
			const auto scaled = read(out);
			Check(scaled.title != nullptr && U::WritesScale(*scaled.title) && scaled.title->title_render_size, scaled.problem.c_str());
			Check(U::ScaleCodeFits(*scaled.title, shipped.data()), "the code that it means");
			auto other = shipped;
			other[11] ^= 1; // (a byte that would stay)
			Check(!U::ScaleCodeFits(*scaled.title, other.data()), "another code");
			for (const auto& [height, bytes]: {std::pair {1440u, 0x3f2aaaabu}, {1080u, 0x3f000000u}, {2160u, 0x3f800000u}}) {
				auto     code = shipped;
				uint32_t a = 0, b = 0;
				U::WriteScaleCode(*scaled.title, height, code.data());
				std::memcpy(&a, code.data() + 2, 4), std::memcpy(&b, code.data() + 6, 4);
				Check(code[0] == 0x48 && a == bytes && b == bytes && code[10] == 11 && code[11] == 12 && code[12] == 0x90, "the scale twice, and what lies between the pieces");
			}
			Check(U::RenderHeight(*scaled.title, nullptr, 0, 50) == 1080 && U::RenderHeight(*scaled.title, nullptr, 0, 75) == 1656 && U::RenderHeight(*scaled.title, nullptr, 1000, 0) == 1008 &&
			          U::RenderHeight(*scaled.title, nullptr, 100, 0) == 720,
			      "a percentage of the size it names, in steps, within the range");
			const auto refused = [&](const char* key, const Json& value, const char* field, const char* what) {
				auto bad = out;
				bad["scale_code"][key] = value;
				Check(read(bad).title == nullptr && read(bad).problem.find(field) != std::string::npos, what);
			};
			const auto pieces = [](uint32_t at, const char* to, uint32_t next, const char* then) { return Json::array({Json {{"at", at}, {"to", to}}, Json {{"at", next}, {"to", then}}}); };
			refused("sha256", "0102", "sha256", "a sum that is none");
			refused("bytes", 12, "\"at\"", "a piece past the code that is compared");
			refused("writes", pieces(0, "48b80000000000000000", 12, "9090"), "\"to\"", "one that begins in it and ends past it");
			refused("writes", pieces(0, "48b80000000000000000", 9, "90"), "\"at\"", "one over the other");
			refused("writes", pieces(0, "48b80000000000000100", 12, "90"), "scale_at", "something stands where the scale goes");
			for (const uint32_t at: {7u, 10u, 12u, 13u}) refused("scale_at", Json::array({at}), "scale_at", "a scale that no piece has whole");
			for (const char* to: {"00", "0000", "000000"}) {
				auto bad = out;
				bad["scale_code"]["writes"] = pieces(0, to, 12, "90"), bad["scale_code"]["scale_at"] = Json::array({0});
				Check(read(bad).title == nullptr && read(bad).problem.find("scale_at") != std::string::npos, "a piece that is shorter than a scale");
			}
			auto bad = out;
			bad = out, bad["render_lines"]["default"] = 1400;
			Check(read(bad).title == nullptr && read(bad).problem.find("step") != std::string::npos, "a height between the steps");
		} else {
			out = good, out["compares"][3] = "62e5ef3";
			Check(read(out).title == nullptr, "an address without 0x");
			out = good, out["scale_load"]["resume"] = "0x1000";
			Check(read(out).title == nullptr, "a scale load that cannot reach its resume");
		}
		std::ofstream(path) << "{";
		Check(U::ReadEntry(path).problem == "it is not a JSON object", "a file cut short");
		std::filesystem::remove(path);
	}
	Check(seen >= 5, "the shipped files");
	std::string problem = "x";
	Check(U::Find("PPSA00000", "01.000.000", &problem) == nullptr && problem.empty(), "no file is no problem");
}

// The code of a "jitter_order", run: the sideways jitter of each frame is one of the game's own 32, each once in 32 frames, and the frames of
// either half of a chequer pattern are all over the pixel.
void TestJitterOrder(const Loader::PssrUnlock::Title& t) {
	std::vector<uint8_t> code[2];
	uint32_t             next = t.jitter_order.empty() ? 0 : t.jitter_order[0].rva;
	for (const auto& p: t.jitter_order) {
		Check(p.rva == next, "one piece");
		next = p.rva + p.len;
		code[0].insert(code[0].end(), p.from, p.from + p.len);
		code[1].insert(code[1].end(), p.to, p.to + p.len);
	}
	Check(code[0].size() == 46, "the part with the sideways jitter");
	// What stands before it: rax = 0, xmm2 = 0.5, xmm1 = 1, xmm0 = 0; after it: ret.
	const std::vector<uint8_t> before = {0x31, 0xc0, 0xb9, 0, 0, 0, 0x3f, 0xc5, 0xf9, 0x6e, 0xd1, 0xb9, 0, 0, 0x80, 0x3f, 0xc5, 0xf9, 0x6e, 0xc9, 0xc5, 0xf8, 0x57, 0xc0};
	void* page = mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	Check(page != MAP_FAILED, "a page for code");
	std::array<float, 32> x[2];
	for (int k = 0; k < 2; k++) {
		std::vector<uint8_t> all = before;
		all.insert(all.end(), code[k].begin(), code[k].end());
		all.push_back(0xc3);
		std::memcpy(page, all.data(), all.size());
		for (uint32_t frame = 0; frame < 32; frame++) {
			alignas(16) uint32_t object[0x110 / 4] {};
			object[0x100 / 4] = frame + 32 * 5;
			x[k][frame]       = reinterpret_cast<float (*)(const void*)>(page)(object) - 0.5f;
		}
	}
	munmap(page, 4096);
	std::array<std::array<int, 4>, 2> was {}, now {}; // [every second frame][quarter of the pixel]
	for (size_t i = 0; i < 32; i++) {
		was[i % 2][static_cast<size_t>((x[0][i] + 0.5f) * 4)]++;
		now[i % 2][static_cast<size_t>((x[1][i] + 0.5f) * 4)]++;
	}
	Check(was[0] == std::array {0, 0, 8, 8} && was[1] == std::array {8, 8, 0, 0}, "the game's order: every second frame on one side");
	Check(now[0] == std::array {4, 4, 4, 4} && now[1] == now[0], "the new one: all over the pixel for either half");
	std::sort(x[0].begin(), x[0].end());
	std::sort(x[1].begin(), x[1].end());
	Check(x[0] == x[1] && std::adjacent_find(x[0].begin(), x[0].end()) == x[0].end(), "the same 32 places");
}

// loader/pssrUnlock.h (KYTY_PSSR_BASE): the pure parts of the base-console PSSR path's installer.
void TestPssrUnlock() {
	namespace U = Loader::PssrUnlock;
	const U::Title* t = U::Find("PPSA38500", "01.002.001");
	Check(t != nullptr && U::Find("PPSA38500", "01.002.000") == nullptr && U::Find("PPSA07631", "01.002.001") == nullptr,
	      "PPSA38500 01.002.001 only (PPSA07631 01.005.002 has its own entry)");
	Check(t->sites.size() == 22 && t->shared_blocks == 123 && t->context_blocks == 32, "David's 22 sites and block counts");
	// 01.003.001 is an entry of its own with the same shape; 01.002.001's values are as before.
	const U::Title* t3 = U::Find("PPSA38500", "01.003.001");
	TestJitterOrder(*t);
	TestJitterOrder(*t3);
	Check(t3 != nullptr && t3 != t && t3->sites.size() == t->sites.size() && t3->intact.size() == t->intact.size() &&
	          t3->scale_site == t3->intact[0].rva && t3->scale_resume == t3->intact[1].rva &&
	          t3->scale_resume - t3->scale_site == t->scale_resume - t->scale_site && t3->pool_pages == t->pool_pages &&
	          t3->support_bit == t->support_bit && t3->mode_value == t->mode_value && t3->render_h == t3->render_w + 4,
	      "PPSA38500 01.003.001: the same shape at its own addresses");
	Check(t->code_sizes == std::vector<uint32_t> {0x8f692dc} && t->soc == 0xe0e7650 && t->sites[0] == 0x62e5ef3 && t->sites[21] == 0x642b77a &&
	          t->scale_site == 0x62e6bc5 && t->scale_resume == 0x62e6c07 && t->pool == 0xe3d1f20,
	      "PPSA38500 01.002.001: the entry as before");
	for (size_t i = 0; t3 != nullptr && i < t3->sites.size(); i++) {
		Check(t3->sites[i] + 7 < t3->code_sizes[0] && t3->soc < t3->min_mapped, "01.003.001: a site inside the code, the SoC byte inside the image");
	}
	// cmp byte [rip+disp], 1 at an RVA whose operand is the SoC byte
	uint8_t       cmp[7]  = {0x80, 0x3d, 0, 0, 0, 0, 1};
	const int32_t disp    = static_cast<int32_t>(t->soc) - static_cast<int32_t>(t->sites[0]) - 7;
	std::memcpy(cmp + 2, &disp, 4);
	Check(U::SiteMatches(cmp, t->sites[0], t->soc), "a site compare");
	Check(!U::SiteMatches(cmp, t->sites[0] + 1, t->soc), "the same bytes at another RVA point elsewhere");
	cmp[6] = 0;
	Check(!U::SiteMatches(cmp, t->sites[0], t->soc), "a compare with 0 is not a site (already changed, or another compare)");
	// The scale load: David's bytes (movabs rax; vmovss xmm0, [rax]; jmp +0x32 to 0x62e6c07)
	std::array<uint8_t, 16> code {};
	Check(U::ScaleLoad(0x1122334455667788ull, t->scale_site, t->scale_resume, &code), "the resume is in rel8 reach");
	const uint8_t want[16] = {0x48, 0xb8, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0xc5, 0xfa, 0x10, 0x00, 0xeb, 0x32};
	Check(std::memcmp(code.data(), want, 16) == 0, "scale load bytes as David's");
	Check(!U::ScaleLoad(0, 0x1000, 0x2000, &code), "a resume out of reach is refused");
	// The render height: Render resolution, else the HLX preset, else 1080p; 720..1440
	Check(U::RenderHeight(*t, nullptr, 0, 0) == 1080, "default 1080p (David's Performance)");
	Check(U::RenderHeight(*t, "performance", 0, 0) == 1080 && U::RenderHeight(*t, "quality", 0, 0) == 1440 &&
	          U::RenderHeight(*t, "balanced", 0, 0) == 1270 && U::RenderHeight(*t, "ultra_performance", 0, 0) == 720,
	      "HLX presets by their ratio at 2160");
	Check(U::RenderHeight(*t, "dlaa", 0, 0) == 1440 && U::RenderHeight(*t, "ultra_quality", 0, 0) == 1440,
	      "above 1440p is clamped (the title's pool)");
	Check(U::RenderHeight(*t, "quality", 900, 0) == 900, "a Fixed Render resolution wins over the preset");
	Check(U::RenderHeight(*t, nullptr, 0, 75) == 1080 && U::RenderHeight(*t, nullptr, 0, 50) == 720,
	      "Scale is a percent of the base console's 1440p");
	Check(U::RenderHeight(*t, nullptr, 540, 0) == 720, "below 720p is clamped");
	for (uint32_t h: {720u, 900u, 1080u, 1270u, 1296u, 1440u}) {
		const float s = U::ScaleFor(*t, h);
		Check(static_cast<uint32_t>(s * 2160.0f) == h || static_cast<uint32_t>(s * 2160.0f) + 1 == h, "scale gives the height back");
	}
	Check(U::RenderSizeOk(*t, 1920, 1080) && U::RenderSizeOk(*t, 1280, 720) && U::RenderSizeOk(*t, 2560, 1440),
	      "720p..1440p 16:9");
	Check(!U::RenderSizeOk(*t, 2944, 1656) && !U::RenderSizeOk(*t, 960, 540) && !U::RenderSizeOk(*t, 1920, 1440),
	      "outside the range or the aspect");
	// The renderer's state at a PSSR stage
	U::Renderer st {0, 0x30, 5, 1920, 1080, 3840, 2160, 3840, 2160, 0x2d80};
	Check(U::Ready(*t, st, 1080), "base console, PSSR mode, the chosen size, 4K post chain, the pool");
	Check(!U::Ready(*t, st, 1440), "another size than asked for");
	st.soc = 1;
	Check(!U::Ready(*t, st, 1080), "a Pro SoC");
	st.soc  = 0;
	st.mode = 6;
	Check(!U::Ready(*t, st, 1080), "not the PSSR mode");
	st.mode   = 5;
	st.post_w = 1920;
	Check(!U::Ready(*t, st, 1080), "a smaller post chain");
	// The library's blocks inside the title's direct memory (any size, not a fixed 12800 MiB)
	struct Block {
		uint64_t offset, size;
	} blocks[] = {{0, U::kBlock}, {U::kBlock, U::kBlock}};
	Check(U::Contiguous(blocks, 2, 2, 12000 * U::kMiB), "two contiguous blocks");
	Check(!U::Contiguous(blocks, 2, 3, 12000 * U::kMiB), "another count than the title's");
	blocks[1].offset *= 2;
	Check(!U::Contiguous(blocks, 2, 2, 12000 * U::kMiB), "a hole");
	blocks[0].offset = 12000 * U::kMiB - U::kBlock;
	blocks[1].offset = 12000 * U::kMiB;
	Check(!U::Contiguous(blocks, 2, 2, 12000 * U::kMiB), "past the direct memory");
	Check(U::Contiguous(blocks, 2, 2, 12800 * U::kMiB), "inside a larger direct memory");
	constexpr uint64_t kSmall = 64 * 1024;
	blocks[0] = {U::kBlock + kSmall, kSmall}, blocks[1] = {U::kBlock + 2 * kSmall, kSmall};
	Check(U::Contiguous(blocks, 2, 2, 12000 * U::kMiB, kSmall) && !U::Contiguous(blocks, 2, 2, 12000 * U::kMiB), "smaller blocks, where the file says so");
	Check(U::Apart(blocks, 2, 2, 12000 * U::kMiB, nullptr, 0, kSmall) && !U::Apart(blocks, 2, 2, 12000 * U::kMiB), "and one by one");
	Check(!U::Enabled() && U::SharedBlocks() == 0 && !U::AcceptsOutput(3840, 2160), "nothing active without the installer");
}

// loader/pssrUnlock.h's second kind of entry (PPSA07631 01.005.002, 2026-12-20): one byte patch at the PSSR plugin's
// start, the title's own dynamic resolution, the library's blocks one by one.
void TestPssrUnlockSaros() {
	namespace U = Loader::PssrUnlock;
	const U::Title* t = U::Find("PPSA07631", "01.005.002");
	Check(t != nullptr && U::Find("PPSA07631", "01.005.001") == nullptr, "PPSA07631 01.005.002 only");
	Check(t->sites.empty() && t->patches.size() == 1 && t->title_render_size && t->blocks_apart && t->scale_site == 0,
	      "patches, no compare sites or scale load");
	Check(t->shared_blocks == 123 && t->context_blocks == 32 && t->output_w == 3840 && t->output_h == 2160, "blocks and output");
	const auto& pt = t->patches[0];
	Check(pt.rva == 0xc68a53 && pt.len == 5, "the call at the plugin's start");
	const uint8_t call[8] = {0xe8, 0xcc, 0x05, 0x00, 0x00, 0x84, 0xc0, 0x75}; // call 0xc69024; test al, al; jne
	Check(Loader::PatchMatches(call, pt), "the shipped call matches");
	const uint8_t mov[5] = {0xb0, 0x01, 0x0f, 0x1f, 0x00}; // mov al, 1; nop dword [rax]
	Check(std::memcmp(pt.to, mov, 5) == 0 && !Loader::PatchMatches(mov, pt), "the patch's bytes; an already patched site does not match");
	uint8_t other[8];
	std::memcpy(other, call, 8);
	other[1] = 0xcd;
	Check(!Loader::PatchMatches(other, pt), "a call elsewhere does not match");
	U::Title::Patch empty {};
	Check(!Loader::PatchMatches(call, empty), "a zero-length patch never matches");
	// No renderer state: any state is ready (each dispatch's size is checked by the bridge)
	Check(U::Ready(*t, U::Renderer {}, 0) && U::Ready(*t, U::Renderer {1, 0, 0, 0, 0, 0, 0, 0, 0, 0}, 1080), "no renderer state");
	// The dynamic resolution's sizes: 41.666 % .. 60 % of 4K, any floor or Fixed the rows allow, 16:9 within a pixel
	Check(U::RenderSizeOk(*t, 1600, 900) && U::RenderSizeOk(*t, 2304, 1296) && U::RenderSizeOk(*t, 1744, 981) &&
	          U::RenderSizeOk(*t, 640, 360) && U::RenderSizeOk(*t, 3840, 2160),
	      "360p..2160p at 16:9");
	Check(U::RenderSizeOk(*t, 1745, 981) && !U::RenderSizeOk(*t, 1750, 981) && !U::RenderSizeOk(*t, 600, 338), "aspect, range");
	// Blocks one by one
	struct Block {
		uint64_t offset, size;
	} b[] = {{10 * U::kBlock, U::kBlock}, {3 * U::kBlock, U::kBlock}, {7 * U::kBlock, U::kBlock}};
	Check(U::Apart(b, 3, 3, 12000 * U::kMiB), "three blocks anywhere, in any order");
	Check(!U::Apart(b, 3, 2, 12000 * U::kMiB) && !U::Apart(b, 2, 3, 12000 * U::kMiB), "another count");
	const uint64_t shared[] = {7 * U::kBlock};
	Check(!U::Apart(b, 3, 3, 12000 * U::kMiB, shared, 1), "a block the shared resources hold");
	b[2].offset = 3 * U::kBlock;
	Check(!U::Apart(b, 3, 3, 12000 * U::kMiB), "the same block twice");
	b[2].offset = 7 * U::kBlock + 4096;
	Check(!U::Apart(b, 3, 3, 12000 * U::kMiB), "a misaligned block");
	b[2].offset = 12000 * U::kMiB - U::kBlock;
	Check(U::Apart(b, 3, 3, 12000 * U::kMiB), "the last block of the direct memory");
	b[2].offset = 12000 * U::kMiB;
	Check(!U::Apart(b, 3, 3, 12000 * U::kMiB), "past the direct memory");
	b[2]        = {7 * U::kBlock, U::kBlock / 2};
	Check(!U::Apart(b, 3, 3, 12000 * U::kMiB), "a half block");
	Check(!U::Apart(static_cast<const Block*>(nullptr), 0, 0, 12000 * U::kMiB), "no blocks");

	// A session: the inputs may be larger images than the frame's size (the dynamic resolution's buffers are at its
	// largest size); the frame's size moves within the range without a new session.
	Check(!U::DynamicInputs() && !U::OwnsScale() && !U::BlocksApart(), "nothing active without the installer");
	static uint32_t max_w = 2304, max_h = 1296;
	static const U::Session saros {0, t, 0, 0, 12000 * U::kMiB, nullptr, nullptr, [](uint32_t* w, uint32_t* h) {
		                               *w = max_w;
		                               *h = max_h;
	                               }};
	U::g_active.store(&saros);
	uint32_t mw = 0, mh = 0;
	U::MaxRender(&mw, &mh);
	Check(U::DynamicInputs() && !U::OwnsScale() && U::BlocksApart() && mw == 2304 && mh == 1296, "the session's kind and range");
	max_w = 5000;
	max_h = 2400;
	U::MaxRender(&mw, &mh);
	Check(mw == 3840 && mh == 2160, "the range is kept within the output");
	max_w = 2304;
	max_h = 1296;
	Check(U::SetLiveHeight(1080) == 0 && U::g_scale == 0.5f, "no live scale: the title's own resolution");
	Packet p = Ppsa38500At1080(); // (the PSSR library's contract: the same formats on every title)
	p.e.dispatch_id = p.e.context_generation = 1;
	p.r.width  = 1600;
	p.r.height = 900;
	SetTexture(p.r.output, 3840, 2160, kRgba16f, 0x100000000ull, 27);
	SetTexture(p.r.input, 2304, 1296, kRgba16f, 0x200000000ull, 27);
	SetTexture(p.r.depth, 2304, 1296, kR32f, 0x300000000ull, 24);
	SetTexture(p.r.motion, 2304, 1296, kRg16f, 0x400000000ull, 27);
	SetTexture(p.r.exposure, 1, 1, 77, 0x500000000ull);
	p.r.depth[6] = p.r.motion[6] = 1u << 21u;
	p.r.depth[3]  = (p.r.depth[3] & ~4095u) | 516;
	p.r.motion[3] = (p.r.motion[3] & ~4095u) | 556;
	const auto assess = [&] { return Assess(true, p.r, &p.e, false, false, true, true); };
	Check(BaseConsoleViews(p.r, p.e, Session()) && assess().LinearReady(), "a 1600x900 frame in 2304x1296 images");
	p.r.width  = 2304;
	p.r.height = 1296;
	Check(BaseConsoleViews(p.r, p.e, Session()), "the frame at the images' size");
	p.r.width  = 2320;
	p.r.height = 1305;
	Check(!BaseConsoleViews(p.r, p.e, Session()), "a frame larger than its images");
	p.r.width  = 1600;
	p.r.height = 900;
	SetTexture(p.r.output, 2304, 1296, kRgba16f, 0x100000000ull, 27);
	Check(!BaseConsoleViews(p.r, p.e, Session()), "the output stays exactly the context's 4K");
	SetTexture(p.r.output, 3840, 2160, kRgba16f, 0x100000000ull, 27);
	static const U::Session ppsa38500 {0, U::Find("PPSA38500", "01.002.001"), 1920, 1080, 12800 * U::kMiB, nullptr};
	U::g_active.store(&ppsa38500);
	Check(!U::DynamicInputs() && U::OwnsScale() && !BaseConsoleViews(p.r, p.e, Session()), "the other kind of entry keeps exact sizes");
	U::g_active.store(nullptr);
	// The packet as Saros sends it (run ip-sp-pf4-192540): libPsml's standard output (11_11_10, standard tiling), an
	// R11G11B10F colour, an infinite far plane (issues kNonFiniteDepthRange).
	Packet q = Ppsa38500At1080();
	q.e.dispatch_id = q.e.context_generation = 1;
	SetTexture(q.r.output, 3840, 2160, kR11g11b10f, 0x100000000ull, 1);
	SetTexture(q.r.input, 1920, 1080, kR11g11b10f, 0x200000000ull, 27);
	q.e.present |= Libs::Graphics::Pssr::kHasDepthRange;
	q.e.depth_range[0] = 10.0f;
	q.e.depth_range[1] = INFINITY;
	q.e.issues |= Libs::Graphics::Pssr::kNonFiniteDepthRange;
	const auto qv = Assess(true, q.r, &q.e, false, false, true, true);
	Check(qv.LinearReady(), "the standard output takes the spatial write on the base path");
	Check(InfiniteFar(q.e), "an infinite far plane");
	q.e.depth_range[1] = NAN;
	Check(!InfiniteFar(q.e) && !UpscalerContract(q.r, q.e, qv), "a NaN far plane is no infinite one");
	q.e.depth_range[1] = 10000.0f;
	Check(!InfiniteFar(q.e), "a finite far plane");
}

// PPSA03671 01.001.005: patches, a render size the title steps, a profile beside the route.
void TestPssrUnlockSteps() {
	namespace U = Loader::PssrUnlock;
	const U::Title* t = U::Find("PPSA03671", "01.001.005");
	Check(t != nullptr && U::Find("PPSA03671", "01.001.004") == nullptr, "PPSA03671 01.001.005 only");
	Check(t->sites.empty() && t->jitter_order.empty() && t->patches.size() == 7 && t->title_render_size && t->auto_exposure, "patches, its own render size");
	Check(U::BlocksMiB(*t) == 4 && t->blocks_apart, "a block each: 4 MiB, for the title has none to spare");
	uint32_t bytes = 0;
	for (const auto& p: t->patches) {
		for (int i = 0; i < p.len; i++) bytes += p.from[i] != p.to[i];
		const bool kept = std::any_of(t->intact.begin(), t->intact.end(), [&](const auto& s) { return s.rva <= p.rva && s.rva + s.bytes >= p.rva + p.len; });
		Check(kept, "each place is compared with the file");
	}
	Check(bytes == 17, "what differs");
	// Its Performance mode's output and its Fidelity mode's, on one context
	static const U::Session session {0, t, 0, 0, 12000 * U::kMiB, nullptr};
	U::g_active.store(&session);
	Check(U::AcceptsOutput(3840, 2160) && U::AcceptsOutput(2560, 1440) && U::AutoExposure() && U::DynamicInputs(), "both of its outputs");
	Check(U::RenderSizeOk(*t, 3328, 1872) && U::RenderSizeOk(*t, 2560, 1440) && U::RenderSizeOk(*t, 1280, 720), "the ends of its steps");
	U::g_active.store(nullptr);
}

// PPSA26344 02.002.000: no blocks for the library, compressed images.
void TestPssrUnlockWithoutBlocks() {
	namespace U = Loader::PssrUnlock;
	const U::Title* t = U::Find("PPSA26344", "02.002.000");
	Check(t != nullptr && U::Find("PPSA26344", "02.001.000") == nullptr, "PPSA26344 02.002.000 only");
	Check(t->sites.empty() && t->patches.size() == 4 && t->title_render_size && t->auto_exposure && t->jitter_order.empty(), "patches, its own render size");
	Check(U::BlocksMiB(*t) == 0, "nothing for the library");
	Check(U::RenderSizeOk(*t, 3840, 2160) && U::RenderSizeOk(*t, 2304, 1296) && U::RenderSizeOk(*t, 1280, 720), "its sizes");
}

// PPSA01317: a render scale in its code, no PSSR for a VR headset.
void TestPssrUnlockScaleCode() {
	// (The sums of FIPS 180-4's examples: none, one block, two.)
	const auto sum = [](std::string_view text) {
		std::string out;
		for (const uint8_t byte: Common::Sha256({reinterpret_cast<const uint8_t*>(text.data()), text.size()})) {
			char two[3];
			std::snprintf(two, sizeof(two), "%02x", byte);
			out += two;
		}
		return out;
	};
	Check(sum("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "nothing");
	Check(sum("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "one block");
	Check(sum("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") == "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "two");
	namespace U = Loader::PssrUnlock;
	const U::Title* t = U::Find("PPSA01317", "01.710.000");
	Check(t != nullptr && U::Find("PPSA01317", "01.700.000") == nullptr, "PPSA01317 01.710.000 only");
	Check(t->sites.empty() && t->patches.size() == 13 && t->jitter_order.empty() && t->title_render_size && U::WritesScale(*t) && t->headset_without_pssr && t->auto_exposure, "what it is");
	Check(U::BlocksMiB(*t) == 0, "nothing for the library");
	// The new code by its meaning: the scale twice for the scene (+0x110), 1.0 twice for the pair beside it (+0x12c).
	std::vector<uint8_t> code(t->scale_code.bytes, 0xcc);
	U::WriteScaleCode(*t, 1440, code.data());
	const float two_thirds = 1440.0f / 2160.0f;
	float       first[2] {}, second[2] {};
	Check(code.size() == 59 && code[0] == 0x48 && code[1] == 0xb8 && code[17] == 0x48 && code[18] == 0xb8, "they stand in instructions that take 8 bytes");
	Check(std::all_of(code.begin() + 40, code.begin() + 53, [](uint8_t byte) { return byte == 0xcc; }), "the copy of the pair behind them stays the title's");
	std::memcpy(first, code.data() + 2, 8), std::memcpy(second, code.data() + 19, 8);
	Check(first[0] == two_thirds && first[1] == two_thirds && second[0] == 1.0f && second[1] == 1.0f, "the scales");
	for (uint32_t h = 720; h <= 2160; h += 72) {
		const double width = 3840.0 * static_cast<float>(static_cast<double>(h) / 2160.0);
		Check(std::lround(width / 128.0) * 128 == static_cast<long>(h * 16 / 9) && U::RenderSizeOk(*t, h * 16 / 9, h), "the title's own rounding leaves the size as it is");
	}
	Check(U::RenderHeight(*t, "quality", 0, 0) == 1440 && U::RenderHeight(*t, nullptr, 0, 100) == 2160, "1440 without a choice");
}

// An output below the context's, which a title that sets its render size itself may ask for (a 2560x1440 one with a 3840x2160 context).
void TestSmallerOutput() {
	namespace U = Loader::PssrUnlock;
	static const U::Session dynamic {0, U::Find("PPSA07631", "01.005.002"), 0, 0, 12000 * U::kMiB, nullptr};
	static const U::Session scaled {0, U::Find("PPSA38500", "01.002.001"), 1920, 1080, 12800 * U::kMiB, nullptr};
	U::g_active.store(&dynamic);
	Check(U::AcceptsOutput(3840, 2160) && U::AcceptsOutput(2560, 1440) && U::AcceptsOutput(960, 540), "the title's output and smaller ones");
	Check(!U::AcceptsOutput(2560, 1600) && !U::AcceptsOutput(1920, 1440) && !U::AcceptsOutput(640, 360) && !U::AcceptsOutput(7680, 4320), "another shape, too small, too large");
	Packet     p      = Ppsa38500At1080();
	const auto assess = [&] { return Assess(true, p.r, &p.e, false, false, true, true); };
	const auto usable = [&] { return UpscalerContract(p.r, p.e, assess()); };
	Check(usable() && WrittenBy(p.e) == Picture::Size {3840, 2160}, "4K, and a packet without a size of its own");
	SetTexture(p.r.output, 2560, 1440, kR11g11b10f, 0x100000000ull);
	Check(assess().temporal == kOutputSize && !usable(), "the image is smaller than what the packet says it writes");
	p.e.output_width = 2560, p.e.output_height = 1440;
	Check(assess().TemporalReady() && usable() && WrittenBy(p.e) == Picture::Size {2560, 1440}, "it says so");
	p.e.output_width = p.e.output_height = 0, p.e.context_width = 2560, p.e.context_height = 1440;
	Check(usable(), "a context of that size");
	SetTexture(p.r.output, 3840, 2160, kR11g11b10f, 0x100000000ull);
	Check(!usable(), "a context smaller than the image");
	SetTexture(p.r.output, 2560, 1600, kR11g11b10f, 0x100000000ull);
	p.e.context_width = 2560, p.e.context_height = 1600;
	Check(!usable(), "another shape");
	U::g_active.store(&scaled);
	Check(U::AcceptsOutput(3840, 2160) && !U::AcceptsOutput(2560, 1440), "a title whose render size Kyty sets: 4K alone");
	p.e.context_height = 1440;
	SetTexture(p.r.output, 2560, 1440, kR11g11b10f, 0x100000000ull);
	Check(!usable(), "and so its packets");
	U::g_active.store(nullptr);
}

// The two titles of the older library, as their files say it: PPSA01341 has the later call of it, PPSA21564 the earlier one.
void TestPssrUnlockOlder() {
	namespace U = Loader::PssrUnlock;
	const U::Title *a = U::Find("PPSA01341", "01.007.000"), *b = U::Find("PPSA21564", "01.019.000");
	Check(a != nullptr && b != nullptr && U::Find("PPSA38500", "01.002.001")->form.source == Pssr::Source::Mfsr2, "two of the older library, the others of the newer");
	Check(a->form.source == Pssr::Source::Psml && !a->form.standard_depth && !a->form.jitter_in_motion && a->form.motion_gamma == 1 && a->form.mask_left_out && !a->form.previous_depth_left_out,
	      "PPSA01341: reversed depth, no jitter in its motion, a mask of its own");
	Check(b->form.source == Pssr::Source::PsmlLegacy && b->form.standard_depth && b->form.jitter_in_motion && b->form.motion_gamma == 1 && b->form.mask_left_out && b->form.previous_depth_left_out,
	      "PPSA21564: depth that is not reversed, jitter in its motion, a mask and a previous depth");
	for (const auto* t: {a, b}) {
		Check(t->shared_blocks == 1 && t->context_blocks == 1 && !t->blocks_apart && t->memory_type == 12 && t->title_render_size && t->output_w == 3840, "one block each, the title's own render size");
	}
	Check(a->form.output_exposed && !b->form.output_exposed, "PPSA01341 wants its picture exposed");
	Check(a->block_bytes == U::kBlock && b->block_bytes == 64 * 1024, "PPSA21564 has no room for two whole blocks");
	Check(U::BlocksMiB(*a) == 4 && U::BlocksMiB(*b) == 1, "what the menu counts for them");
	const auto scene = std::ranges::find(b->patches, 0xc80db6u, &U::Title::Patch::rva);
	Check(scene != b->patches.end() && scene->len == 8 && scene->from[4] == 0 && scene->to[4] == 1, "PPSA21564: a scene does not switch PSSR off");
	Check(U::RenderSizeOk(*a, 2560, 1440) && U::RenderSizeOk(*a, 3840, 2160) && U::RenderSizeOk(*a, 1280, 720) && !U::RenderSizeOk(*a, 1264, 711), "PPSA01341: 720 lines and more");
	const auto least = std::ranges::find(a->patches, 0xa5371du, &U::Title::Patch::rva);
	Check(least != a->patches.end() && least->len == 4, "PPSA01341: its own smallest size, 1080 lines, is changed");
	int32_t from = 0, to = 0;
	if (least != a->patches.end()) {
		std::memcpy(&from, least->from, 4);
		std::memcpy(&to, least->to, 4);
	}
	Check(0xa53721 + from == 0x237e77c && 0xa53721 + to == 0x237e6c8, "the comparison reads the program's 720.0 where it read 1080.0");
	{
		namespace RR = RenderResolution;
		for (const int n: RR::kScaleSteps) {
			const auto h = static_cast<uint32_t>(std::min(RR::ModeTableHeight({RR::Kind::Scale, n}, RR::kModeTableHeight), 2160));
			Check(U::RenderSizeOk(*a, static_cast<uint32_t>(RR::ModeTableWidth(static_cast<int>(h))), h), "PPSA01341: PSSR runs at every Scale of the rows");
		}
	}
	Check(U::RenderSizeOk(*b, 2432, 1368) && U::RenderSizeOk(*b, 3328, 1872), "PPSA21564: the sizes it plays at");

	static const U::Session older {0x10000000, a, 0, 0, 12000 * U::kMiB, nullptr}, other {0x10000000, b, 0, 0, 12000 * U::kMiB, nullptr};
	uint64_t pointer = 0;
	uint32_t value   = 0;
	Check(!U::OpenForPsml() && !U::OpenFor(Pssr::Source::Psml) && !U::MirrorAt(&pointer, &value), "no route: nothing is open");
	U::g_active.store(&older);
	Check(U::OpenForPsml() && U::OpenFor(Pssr::Source::Psml) && !U::OpenFor(Pssr::Source::PsmlLegacy) && !U::OpenFor(Pssr::Source::Mfsr2), "one library, one of its calls");
	Check(U::MirrorAt(&pointer, &value) && pointer == 0x10000000 + 0x2ee5588 && value == 1, "where PPSA01341 says that it mirrors its picture");
	U::g_active.store(&other);
	Check(U::OpenForPsml() && U::OpenFor(Pssr::Source::PsmlLegacy) && !U::MirrorAt(&pointer, &value), "PPSA21564's");
	U::g_active.store(nullptr);

	Check(a->held_back_mib == 8 && b->held_back_mib == 0, "memory held back for the library");
	Check(U::WithoutHeldBack(100 * U::kMiB) == 100 * U::kMiB, "nothing is held back without a route");
	U::g_held_back.store(8 * U::kMiB);
	Check(U::WithoutHeldBack(100 * U::kMiB) == 92 * U::kMiB && U::WithoutHeldBack(6 * U::kMiB) == 0, "until the library has its blocks");
	U::HeldBackIsTaken();
	Check(U::WithoutHeldBack(6 * U::kMiB) == 6 * U::kMiB, "then all of it is the title's");
}

// A packet of theirs, as their code makes it.
Packet Older(const Loader::PssrUnlock::Title& t, uint32_t w, uint32_t h) {
	Packet p;
	const bool standard = t.form.standard_depth;
	SetTexture(p.r.output, 3840, 2160, kR11g11b10f, 0x100000000ull);
	SetTexture(p.r.input, w, h, standard ? kRgba16f : kR11g11b10f, 0x200000000ull, 27);
	SetTexture(p.r.depth, w, h, kR32f, 0x300000000ull, 24);
	SetTexture(p.r.motion, w, h, standard ? kRgba16f : kRg16f, 0x400000000ull, 27);
	SetTexture(p.r.exposure, 1, 1, kR32f, 0x500000000ull);
	SetTexture(p.e.particle_mask, w, h, kR8, 0x600000000ull, 27);
	p.r.width = w, p.r.height = h, p.r.context = 42, p.r.pre_exposure = 1;
	p.r.jitter[0] = 0.25f, p.r.jitter[1] = -0.375f;
	p.r.motion_scale[0] = -static_cast<float>(w), p.r.motion_scale[1] = -static_cast<float>(h);
	p.r.flags         = standard ? 0 : Pssr::kReverseDepth;
	p.e.title_flags   = p.r.flags << 15;
	p.e.source        = static_cast<uint32_t>(t.form.source);
	p.e.magic         = Pssr::ExtensionMagic;
	p.e.dwords        = Pssr::ExtensionDwords;
	p.e.context_width = 3840, p.e.context_height = 2160, p.e.context_generation = 1, p.e.dispatch_id = 2;
	p.e.depth_range[0] = 0.1f, p.e.depth_range[1] = 10000;
	p.e.motion_gamma       = 1;
	p.e.previous_jitter[0] = -0.125f, p.e.previous_jitter[1] = 0.125f;
	p.e.present            = Pssr::kHasDepthRange | Pssr::kHasParticleMask | Pssr::kHasPreviousJitter;
	if (standard) {
		SetTexture(p.e.previous_depth, w, h, kR32f, 0x700000000ull, 24);
		p.e.motion_offset[0] = 0.375f, p.e.motion_offset[1] = -0.5f; // the jitter less the one before
		p.e.present |= Pssr::kHasPreviousDepth | Pssr::kHasMotionOffset;
	}
	return p;
}

void TestOlderPackets() {
	namespace U = Loader::PssrUnlock;
	static const U::Session first {0, U::Find("PPSA01341", "01.007.000"), 0, 0, 12000 * U::kMiB, nullptr}, second {0, U::Find("PPSA21564", "01.019.000"), 0, 0, 12000 * U::kMiB, nullptr};
	for (const auto* s: {&first, &second}) {
		const bool   standard = s->title->form.standard_depth;
		const Packet good     = standard ? Older(*s->title, 2432, 1368) : Older(*s->title, 2560, 1440);
		U::g_active.store(s);
		const auto trouble = [&](const Packet& p) {
			const char* why = UpscalerTrouble(p.r, p.e, Assess(true, p.r, &p.e, false, false, true, true), Session());
			return std::string(why != nullptr ? why : "");
		};
		const auto refused = [&](auto change, const char* what) {
			Packet p = good;
			change(p);
			Check(!trouble(p).empty(), what);
			return trouble(p);
		};
		Check(trouble(good).empty(), "the title's own packet");
		Check(!UpscalerContract(good.r, good.e, AssessGpu(good)), "which nothing takes without the route");
		Check(UpscalerFlags(good.r, false) == (Picture::Upscale::kDynamic | Picture::Upscale::kHdr | (standard ? 0u : static_cast<uint32_t>(Picture::Upscale::kInverted))), "depth as it runs");
		Check(refused([](Packet& p) { p.e.source = static_cast<uint32_t>(Pssr::Source::Mfsr2); }, "another library").find("another PSSR") != std::string::npos, "in words");
		refused([](Packet& p) { p.r.flags ^= Pssr::kReverseDepth, p.e.title_flags ^= Pssr::kReverseDepth << 15; }, "depth the other way round");
		refused([](Packet& p) { p.e.motion_gamma = 0; }, "another curve");
		refused([](Packet& p) { p.e.title_flags |= 1u << 14; }, "a flag that nobody knows");
		refused([](Packet& p) { p.e.title_flags |= Pssr::kReverseDepth; }, "a flag in the newer library's place");
		refused([](Packet& p) { p.e.present |= Pssr::kHasVrLookup; }, "a headset's table");
		refused([](Packet& p) { p.r.pre_exposure = 0; }, "no pre-exposure");
		refused([](Packet& p) { p.e.motion_offset[0] += 0.25f, p.e.present |= Pssr::kHasMotionOffset; }, "an offset that is not the jitter's");
		if (standard) {
			refused([](Packet& p) { p.e.present &= ~Pssr::kHasPreviousJitter; }, "an offset with no jitter to compare with");
			Packet p = good; // the title's first picture, and each after a new size: no past, so no motion
			p.r.flags |= Pssr::kReset, p.e.present &= ~Pssr::kHasPreviousJitter;
			Check(trouble(p).empty(), "a reset");
		} else {
			refused([](Packet& p) { p.e.present |= Pssr::kHasPreviousDepth; }, "a previous depth that its file does not name");
		}
	}
	U::g_active.store(nullptr);
}

// The base-console path's views (David's ff960df01 / 1c53e545a test, with the session's render range).
void TestBaseViews() {
	namespace U = Loader::PssrUnlock;
	Packet p = Ppsa38500At1080();
	p.e.dispatch_id = p.e.context_generation = 1;
	SetTexture(p.r.output, 3840, 2160, kRgba16f, 0x100000000ull, 27);
	SetTexture(p.r.input, 1920, 1080, kRgba16f, 0x200000000ull, 27);
	SetTexture(p.r.depth, 1920, 1080, kR32f, 0x300000000ull, 24);
	SetTexture(p.r.motion, 1920, 1080, kRg16f, 0x400000000ull, 27);
	SetTexture(p.r.exposure, 1, 1, 77, 0x500000000ull);
	p.r.depth[6] = p.r.motion[6] = 1u << 21u;
	p.r.depth[3]  = (p.r.depth[3] & ~4095u) | 516;
	p.r.motion[3] = (p.r.motion[3] & ~4095u) | 556;
	p.e.present |= Pssr::kHasDepthRange;
	p.e.depth_range[0] = 0.15f;
	p.e.depth_range[1] = 10000;
	float proj[16] {};
	proj[5]  = 6.249f;
	proj[0]  = proj[5] * 9 / 16;
	proj[8]  = 0.09375f / 960;
	proj[9]  = -0.0185185671f / 540;
	proj[10] = 0.15f / (10000 - 0.15f);
	proj[11] = -1;
	proj[14] = proj[10] * 10000;
	p.r.jitter[0] = -0.09375f;
	p.r.jitter[1] = -0.0185185671f;
	Picture::Upscale::CameraPlanes camera;
	Check(MatchProjection(p.r, p.e, proj, &camera), "same scene camera and jitter");
	proj[8] *= -1;
	Check(!MatchProjection(p.r, p.e, proj, &camera), "jitter sign mismatch");
	proj[8] *= -1;
	const auto base = [&] { return Assess(true, p.r, &p.e, false, false, true, true); };
	// (2026-12-20: the spatial write stores through the output's descriptor: any uncompressed colour output takes it on
	// the base path; before, a refused output stayed unwritten, a black scene)
	Check(base().LinearReady(), "the RGBA16F render-target output takes the spatial write");
	static const U::Session session {0, U::Find("PPSA38500", "01.002.001"), 1920, 1080, 12800 * U::kMiB, nullptr};
	U::g_active.store(&session);
	Check(base().TemporalReady() && UpscalerContract(p.r, p.e, base()), "the title's mfsr2 views with a session");
	// KYTY_PSSR_LIVE: the live height is clamped to the path's range and becomes the load's scale.
	Check(U::WantedRenderHeight() == 1080, "the start's height until a live request");
	Check(U::SetLiveHeight(500) == 720 && U::WantedRenderHeight() == 720 && U::g_scale == U::ScaleFor(*session.title, 720),
	      "a live request below 720p is clamped, the scale follows");
	Check(U::SetLiveHeight(1441) == 1440 && U::SetLiveHeight(1297) == 1296, "above 1440p clamped; odd heights made even");
	U::g_live_h.store(0);
	U::g_scale = 0.5f;
	Check(!AssessGpu(p).LinearReady(), "and still refused by the Pro-mode contract");
	Packet q = p; // 720p (the lower end of the session's range)
	q.r.width  = 1280;
	q.r.height = 720;
	SetTexture(q.r.input, 1280, 720, kRgba16f, 0x200000000ull, 27);
	SetTexture(q.r.depth, 1280, 720, kR32f, 0x300000000ull, 24);
	SetTexture(q.r.motion, 1280, 720, kRg16f, 0x400000000ull, 27);
	q.r.depth[6] = q.r.motion[6] = 1u << 21u;
	q.r.depth[3]  = (q.r.depth[3] & ~4095u) | 516;
	q.r.motion[3] = (q.r.motion[3] & ~4095u) | 556;
	Check(Assess(true, q.r, &q.e, false, false, true, true).LinearReady(), "a 720p render on the base path");
	p.r.output[6] |= 1u << 21u;
	Check(!base().LinearReady(), "compressed output");
	p.r.output[6]   = 0;
	// (the title's mfsr2 views, BaseConsoleViews: what the route's HLX input takes; the spatial write needs none of them since
	// 2026-12-20, it stores through the output's own descriptor)
	p.e.dispatch_id = 0;
	Check(!BaseConsoleViews(p.r, p.e, Session()) && base().LinearReady(), "no dispatch serial: not the title's views, the spatial write still");
	p.e.dispatch_id = 3;
	p.r.exposure[0] = p.r.motion[0];
	Check(!BaseConsoleViews(p.r, p.e, Session()), "exposure aliases motion");
	U::g_active.store(nullptr);
	// The reversible exposure curve (David's e7bc2feec/c4afec49e; KYTY_PSSR_TONEMAP_BRIDGE uses it, TestPerceptualBridge)
	for (float c: {0.0f, 0.01f, 0.5f, 1.0f, 8.0f, 100.0f}) {
		const float y = Compress(c, 2.0f);
		Check(y >= 0.0f && y < 1.0f && std::abs(Expand(y, 2.0f) - c) <= 0.02f * c + 1e-4f, "exposure curve inverts");
	}
}

// pssr_pack.s's mode bits.
void TestPackSwitches() {
	Check(PackMode(false, false) == 0, "neither: the plain copy4");
	Check(PackMode(true, false) == kPackCbSil && kPackCbSil == 1, "silhouette repair is pssr_pack.s bit 0");
	Check(PackMode(false, true) == kPackTonemap && kPackTonemap == 2, "exposure compression is bit 1");
	Check(PackMode(true, true) == 3, "both");
}

// KYTY_PSSR_TONEMAP_BRIDGE: the flags, the curve and its inverse (David's c4afec49e TestPerceptualBridge), the exposure
// image it takes and the history reset.
void TestPerceptualBridge() {
	const Packet p = Ppsa38500At1080();
	namespace T    = Picture::Upscale;
	Check(UpscalerFlags(p.r, false) == (T::kDynamic | T::kHdr | T::kInverted), "default HDR flags unchanged");
	Packet a = p;
	a.r.flags |= Pssr::kAutoExposure;
	Check(UpscalerFlags(a.r, true) == (T::kDynamic | T::kInverted), "perceptual bridge clears HDR and AutoExposure");
	Check(UpscalerFlags(p.r, true) == 0x48, "the bridge's helper flags: SDR, inverted, dynamic");
	Check(!ValidExposure(0.0f) && !ValidExposure(-2.0f) && !ValidExposure(NAN) && !ValidExposure(1e7f), "no usable exposure");
	Check(ValidExposure(0.009145f) && ValidExposure(173.0f) && Compress(0.5f, NAN) == Compress(0.5f, 1.0f) && Expand(0.5f, 0.0f) == Expand(0.5f, 1.0f),
	      "noon's and evening's are; 1 stands in for an unusable one");
	// Round-trip accuracy across evening (exp=173), sunset (exp=3.2), and noon (exp=0.009145).
	const float cases[][2] = {{0.0009f, 173.0f}, {0.02f, 173.0f}, {0.1f, 3.2f}, {17.4f, 0.009145f}, {88.1f, 0.009145f}};
	for (const auto& kv: cases) {
		const float y = Compress(kv[0], kv[1]);
		const float r = Expand(y, kv[1]);
		Check(y >= 0.0f && y < 1.0f, "forward output strictly in [0, 1)");
		Check(std::fabs(r - kv[0]) / std::max(kv[0], 1e-5f) < 1e-3f, "perceptual round-trip within 0.1%");
	}
	Check(Compress(-5.0f, 1.0f) == 0.0f && Compress(NAN, 1.0f) == 0.0f, "forward clamps negative and NaN to 0");
	Check(Expand(-1.0f, 1.0f) == 0.0f && Expand(NAN, 1.0f) == 0.0f, "inverse clamps negative and NaN to 0");
	const float hi = Expand(1.5f, 0.001f);
	Check(std::isfinite(hi) && hi <= 65504.0f && hi > 0.0f, "inverse clamps overshoot safely within finite FP16");
	Check(Compress(1e9f, 1.0f) <= std::sqrt(0.999f) && Expand(Compress(1e9f, 1.0f), 1.0f) <= 65504.0f,
	      "the brightest colour stays below 1 and comes back finite");

	// The exposure image: the base console's 1x1 RGBA32F (BaseConsoleViews), R32F and RG32F; nothing else.
	Packet q = Ppsa38500At1080();
	Check(!HasExposureImage(q.r), "no exposure image (the Pro-mode reference packet): no bridge");
	SetTexture(q.r.exposure, 1, 1, 77, 0x500000000ull);
	Check(HasExposureImage(q.r), "1x1 RGBA32F");
	SetTexture(q.r.exposure, 1, 1, kR32f, 0x500000000ull);
	Check(HasExposureImage(q.r), "1x1 R32F");
	SetTexture(q.r.exposure, 1, 1, 64, 0x500000000ull);
	Check(HasExposureImage(q.r), "1x1 RG32F");
	SetTexture(q.r.exposure, 1, 1, kRgba16f, 0x500000000ull);
	Check(!HasExposureImage(q.r), "a 16-bit format is not the exposure the curve was made for");
	SetTexture(q.r.exposure, 2, 1, 77, 0x500000000ull);
	Check(!HasExposureImage(q.r), "not 1x1");
	SetTexture(q.r.exposure, 1, 1, 77, 0x500000000ull);
	q.r.exposure[6] |= 1u << 21u;
	Check(!HasExposureImage(q.r), "compressed");
	SetTexture(q.r.exposure, 1, 1, 77, 0x500000000ull);
	q.r.exposure[3] = (q.r.exposure[3] & ~4095u) | 0xfadu; // X reads Y
	Check(!HasExposureImage(q.r), "X not in place");
	SetTexture(q.r.exposure, 1, 1, 77, 0x100000000ull);
	Check(!HasExposureImage(q.r), "aliases the output the unpack writes");
	Libs::Graphics::Pssr::PacketForm form;
	Check(ExposureTrouble(q.r, form) == nullptr, "nobody asks for an exposed output");
	form.output_exposed = true;
	Check(ExposureTrouble(q.r, form) != nullptr, "an exposed output without an exposure");
	SetTexture(q.r.exposure, 1, 1, kR32f, 0x500000000ull);
	Check(ExposureTrouble(q.r, form) == nullptr, "and with one");

	// The history reset: more than 6x either way between two valid exposures.
	Check(!ExposureJump(1.0f, 1.0f) && !ExposureJump(1.0f, 5.9f) && !ExposureJump(5.9f, 1.0f), "small changes keep the history");
	Check(ExposureJump(0.009145f, 173.0f) && ExposureJump(173.0f, 0.009145f) && ExposureJump(1.0f, 6.5f), "noon <-> evening resets");
	Check(!ExposureJump(0.0f, 173.0f) && !ExposureJump(173.0f, NAN) && !ExposureJump(1e7f, 1.0f), "invalid values never reset");
}

} // namespace

int main() {
	setenv("KYTY_TITLE_PROFILES_DIR", KYTY_TITLE_PROFILES, 1);
	TestReference();
	TestLinearRefusals();
	TestTemporalReport();
	TestUpscalerContract();
	TestModeAndLogGate();
	TestPssrFiles();
	TestPssrUnlock();
	TestPssrUnlockSaros();
	TestPssrUnlockSteps();
	TestPssrUnlockWithoutBlocks();
	TestPssrUnlockScaleCode();
	TestSmallerOutput();
	TestPssrUnlockOlder();
	TestOlderPackets();
	TestBaseViews();
	TestPackSwitches();
	TestPerceptualBridge();
	std::printf("NativeGpuPssrBridgeTests: %d checks passed\n", g_checks);
	return 0;
}
