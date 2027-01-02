#include "graphics/presentation/link/pictureSource.h"

#include "common/logging/log.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/masterSemaphore.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/cadenceSwitches.h"
#include "graphics/presentation/fkat.h"
#include "graphics/presentation/postFx.h"
#include "graphics/presentation/window/postFxPass.h"
#include "graphics/presentation/window/presenterFrames.h"
#include "libs/hdrCalibrationStore.h"
#include "libs/hmd2Picture.h"
#include "transport/sleeper.h"

#include <chrono>
#include <cinttypes>
#include <thread>
#include <utility>

namespace Libs::Link {

using namespace Libs::Graphics;
using KytyLink::NowUs;
namespace HdrCal = Libs::SystemService::HdrCalibration;

namespace {

constexpr uint64_t EYES_US  = 1000000; // so long after its last picture a title is still in the headset
constexpr uint64_t QUIET_US = 1000000; // a picture that stands still goes out again so often: the last one may not have come whole
constexpr uint64_t READY_US = 200; // WaitFor looks each 100: a shorter one says nothing


constexpr uint32_t MOST_FAILED = 3;

// More than 8 bits a colour.
bool HasFineColour(vk::Format format) {
	return format == vk::Format::eA2B10G10R10UnormPack32 || format == vk::Format::eA2R10G10B10UnormPack32 || format == vk::Format::eR16G16B16A16Sfloat;
}

void Turn(vk::CommandBuffer command, vk::Image image, vk::ImageLayout from, vk::ImageLayout to, vk::AccessFlags2 before, vk::AccessFlags2 after, uint32_t from_family = VK_QUEUE_FAMILY_IGNORED,
          uint32_t to_family = VK_QUEUE_FAMILY_IGNORED) {
	vk::ImageMemoryBarrier2 barrier {};
	barrier.srcStageMask        = vk::PipelineStageFlagBits2::eColorAttachmentOutput;
	barrier.srcAccessMask       = before;
	barrier.dstStageMask        = after ? vk::PipelineStageFlagBits2::eColorAttachmentOutput : vk::PipelineStageFlagBits2::eNone;
	barrier.dstAccessMask       = after;
	barrier.oldLayout           = from;
	barrier.newLayout           = to;
	barrier.srcQueueFamilyIndex = from_family;
	barrier.dstQueueFamilyIndex = to_family;
	barrier.image               = image;
	barrier.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers    = &barrier;
	command.pipelineBarrier2(dependency);
}

// For an image that a compute pass writes: `from` a layout to eGeneral.
void TurnForPass(vk::CommandBuffer command, vk::Image image, vk::ImageLayout from, vk::PipelineStageFlags2 before, vk::AccessFlags2 wrote, vk::PipelineStageFlags2 after, vk::AccessFlags2 does,
                 uint32_t from_family = VK_QUEUE_FAMILY_IGNORED, uint32_t to_family = VK_QUEUE_FAMILY_IGNORED) {
	vk::ImageMemoryBarrier2 barrier {};
	barrier.srcStageMask        = before;
	barrier.srcAccessMask       = wrote;
	barrier.dstStageMask        = after;
	barrier.dstAccessMask       = does;
	barrier.oldLayout           = from;
	barrier.newLayout           = vk::ImageLayout::eGeneral;
	barrier.srcQueueFamilyIndex = from_family;
	barrier.dstQueueFamilyIndex = to_family;
	barrier.image               = image;
	barrier.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers    = &barrier;
	command.pipelineBarrier2(dependency);
}

constexpr vk::AccessFlags2 DRAWN = vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite;

// The tables of both eyes as they go out: places from 0 to 65535.
std::vector<uint16_t> Tables(const Hmd2::SpreadTables& t) {
	std::vector<uint16_t> out;
	out.reserve(2 * (t.columns[0].size() + t.rows[0].size()));
	for (size_t eye = 0; eye < 2; eye++) {
		for (const auto* table: {&t.columns[eye], &t.rows[eye]}) {
			for (const float v: *table) {
				out.push_back(static_cast<uint16_t>(v * 65535.0f + 0.5f));
			}
		}
	}
	return out;
}

} // namespace

PictureSource::PictureSource(GraphicContext& graphics, KytyLink::HostSession& session, const Settings& settings)
    : m_graphics(graphics), m_session(session), m_settings(settings), m_coder(graphics) {}

PictureSource::~PictureSource() = default; // (after Close)

Coder::Images PictureSource::Images() {
	return {&m_slots[0].image, &m_slots[1].image, &m_slots[2].image, &m_slots[3].image};
}

void PictureSource::NotSent(uint64_t number, const char* why) const {
	if (Fkat::On()) {
		Picture::Control::ThePaceLog().Words('X', "%" PRIu64 " %s", number, why);
	}
}

bool PictureSource::EyesNow() const {
	return m_two_eyes.load(std::memory_order_relaxed) && NowUs() - m_eyes_at.load(std::memory_order_relaxed) < EYES_US;
}

bool PictureSource::AsksForScreen() const {
	return m_ask.Is() && TakesScreen() && m_ask.Is(NowUs());
}

KytyLink::HostOffer PictureSource::Offer() {
	std::lock_guard     lock(m_offer_mutex);
	const auto          screen = RoundedUp(m_most.Of(m_screen, false), false), eyes = RoundedUp(m_most.Of(m_eyes, true), true);
	// (the pictures for a headset are SDR, whatever bits a colour they have: docs/VR.md)
	const bool          title_hdr = m_screen_hdr && m_eyes == Size {}, hdr = m_settings.hdr && title_hdr;
	KytyLink::HostOffer offer {.width = screen.width, .height = screen.height, .eyes_width = eyes.width, .eyes_height = eyes.height,
	                           .colour = hdr ? KytyLink::Colour::Hdr10 : KytyLink::Colour::Sdr709, .title_hdr = title_hdr,
	                           .full_colour = m_settings.colour && !m_no_full, .rate = m_rate};
	if (!m_settings.sound) {
		offer.sound.reset();
	}
	if (const auto l = HdrCal::Store::Given()) { // for the app's screen: the title keeps to it
		offer.title_light = KytyLink::LightOfNits(l->peak, l->frame, l->min);
	}
	return offer;
}

void PictureSource::Say() {
	std::lock_guard lock(m_say_mutex);
	m_session.Offer(Offer()); // (which only copies it, with a lock of its own that calls nobody)
}

// ---- The threads that draw

// A free image of the size and colour that is wanted; null: not now.
PictureSource::Slot* PictureSource::Take(const KytyLink::PictureWanted& wanted, bool fine, MasterSemaphore& semaphore) {
	const bool hdr = wanted.colour == KytyLink::Colour::Hdr10;
	const Kind kind {{wanted.width, wanted.height}, hdr, fine && !hdr && !m_no_fine, KytyLink::IsFullColour(wanted.codec)};
	if (m_made != kind) {
		if (m_need != kind && m_refused != kind) {
			m_need = kind;
			m_news.notify_all();
		}
		return nullptr;
	}
	for (int i = 0; i < Coder::SLOTS; i++) {
		auto& slot = m_slots[static_cast<size_t>(i)];
		if (i == m_held || m_waiting.Has(i)) {
			continue;
		}
		if (slot.semaphore != nullptr && slot.semaphore != &semaphore) { // (drawn by another thread's commands, which may still come)
			slot.semaphore->Refresh();
			if (!slot.semaphore->IsFree(slot.tick)) {
				continue;
			}
		}
		slot.wanted = wanted;
		slot.serial = 0;
		slot.tables.clear();
		slot.facts              = {};
		slot.facts.frame        = ++m_number;
		slot.facts.codec        = wanted.codec;
		slot.facts.colour       = wanted.colour;
		slot.facts.coded_width  = m_made.size.width;
		slot.facts.coded_height = m_made.size.height;
		slot.facts.bits         = m_made.fine ? 10 : 8;
		return &slot;
	}
	m_missed++; // (all are with the coder or on their way to it)
	return nullptr;
}

// By a compute pass the image is written in eGeneral, and stays there for the coder.
void PictureSource::Begin(vk::CommandBuffer command, Slot& slot, bool by_pass) {
	if (by_pass) {
		TurnForPass(command, slot.image.image, vk::ImageLayout::eUndefined, vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryWrite, vk::PipelineStageFlagBits2::eComputeShader,
		            vk::AccessFlagBits2::eShaderStorageWrite);
		return;
	}
	Turn(command, slot.image.image, vk::ImageLayout::eUndefined, vk::ImageLayout::eColorAttachmentOptimal, {}, DRAWN);
}

void PictureSource::Finish(vk::CommandBuffer command, Slot& slot, CommandScheduler& scheduler, bool by_pass) {
	auto& semaphore = scheduler.GetMasterSemaphore();
	// Handed over to the coder's device, by the queue that made it.
	if (by_pass) {
		TurnForPass(command, slot.image.image, vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderStorageWrite, vk::PipelineStageFlagBits2::eNone, {},
		            scheduler.RecordingFamily(), VK_QUEUE_FAMILY_EXTERNAL);
	} else {
		Turn(command, slot.image.image, vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eGeneral, vk::AccessFlagBits2::eColorAttachmentWrite, {}, m_graphics.queue_family,
		     VK_QUEUE_FAMILY_EXTERNAL);
	}
	slot.semaphore = &semaphore;
	slot.tick      = semaphore.CurrentTick();
	m_waiting.Add(static_cast<int>(&slot - m_slots.data()));
	m_news.notify_all();
}

void PictureSource::Screen(CommandBuffer& command, CommandScheduler& scheduler, Presenter::Frame& main, const Presenter::Layer& over, Comes how) {
	if (!m_open || main.image.image == nullptr) {
		return;
	}
	const auto now = NowUs();
	const Size from {main.image.extent.width, main.image.extent.height};
	const bool had = how == Comes::Once ? main.serial <= m_screen_done : main.streamed == main.serial;
	if (how == Comes::Once ? main.serial > m_screen_seen : !had) {
		m_screen_seen       = std::max(m_screen_seen, main.serial);
		const uint32_t rate = m_screen_rate.Step(now);
		if (!EyesNow()) {
			std::unique_lock lock(m_offer_mutex);
			const bool       hdr   = main.blank ? m_screen_hdr : main.IsHdr(); // (black has no colour of its own: as on the TV)
			const bool       other = m_screen != from || m_screen_hdr != hdr || m_rate != rate;
			m_screen               = from;
			m_screen_hdr           = hdr;
			m_rate                 = rate;
			lock.unlock();
			if (other) {
				Say();
				if (Fkat::On()) {
					Picture::Control::ThePaceLog().Words('H', "%u", rate);
				}
			}
		}
	}
	main.streamed = main.serial;
	if (EyesNow()) {
		return;
	}
	std::lock_guard lock(m_mutex);
	if (!m_open || (had && !m_ask.Is())) {
		return;
	}
	// Kyty's effects, as on a TV of that kind: in HDR the title's PQ values go through them. When the app gets SDR of an HDR picture it goes out without.
	const bool hdr       = m_made.hdr;
	const bool effects   = PostFx::Active() && m_effects && main.IsHdr() == hdr && !VideoOutSourceNeedsDraw(main.source_flags, hdr);
	const bool can_draw  = scheduler.RecordingFamily() == m_graphics.queue_family;
	const bool by_pass   = m_compute != nullptr && over.frame == nullptr && (!effects || !can_draw); // (effects that came on this very moment: from the next picture on)
	if (!by_pass && !can_draw) { // (the app has just gone or come: ByPass was asked before)
		s_refused.fetch_add(1, std::memory_order_relaxed);
		m_ask.Refused(now);
		return;
	}
	const auto wanted = m_session.NextPicture(now, main.serial == std::exchange(m_screen_asked, main.serial));
	m_tells_due       = m_settings.due && wanted.connection != 0 && wanted.due_times;
	Slot*      slot   = wanted.connection != 0 ? Take(wanted, false, scheduler.GetMasterSemaphore()) : nullptr; // (a screen gets 8 bits, as from the display)
	if (main.mark.Is()) {
		static constexpr const char* WHY[] = {"no-image", "nobody", "spare", "left-out"}; // by KytyLink::NotWanted
		Picture::Control::ThePaceLog().Words('S', "%" PRIu64 " %" PRIu64 " %s", main.serial, slot != nullptr ? slot->facts.frame : 0, slot != nullptr ? "taken" : WHY[static_cast<size_t>(wanted.why)]);
	}
	if (slot == nullptr) {
		m_ask.Refused(now);
		return;
	}
	slot->ready_us   = now;
	slot->serial     = main.serial;
	slot->hold       = how == Comes::Later;
	m_due.Forget(main.serial);
	if (slot->hold) {
		m_holds = true;
	} else { // what was to come before it does not any more
		m_waiting.Drop(-1, [this](int i) {
			const auto& held = m_slots[static_cast<size_t>(i)];
			if (held.hold) {
				NotSent(held.facts.frame, "replaced");
			}
			return held.hold;
		});
	}
	const auto cmd   = command.Handle();
	const Size shown = FitInside(from, m_made.size, false);
	if (!main.blank) { // (black has no colour of its own)
		m_title_sdr = !main.IsHdr();
	}
	main.EnsureView(m_graphics);
	main.Transit(cmd, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
	Begin(cmd, *slot, by_pass);
	const auto drawn_so_far = [&] {
		Turn(cmd, slot->image.image, vk::ImageLayout::eColorAttachmentOptimal, vk::ImageLayout::eColorAttachmentOptimal, vk::AccessFlagBits2::eColorAttachmentWrite, DRAWN);
	};
	bool drawn = false;
	if (effects && !by_pass) {
		if (m_postfx == nullptr) {
			m_postfx = std::make_unique<PostFxPass>(m_graphics);
		}
		m_pass->Draw(cmd, nullptr, slot->view, m_made.size, shown, true);
		drawn_so_far();
		drawn = m_postfx->Record(cmd, main.view, {from.width, from.height}, hdr, slot->view, Coder::Format(hdr, false), {m_made.size.width, m_made.size.height}, {{0, 0}, {shown.width, shown.height}});
		if (!drawn) {
			m_effects = false;
			Log::WriteToConsoleAndLog("KytyLink: no memory for the effects of the Picture tab: the app gets its pictures without\n");
		}
	}
	if (!drawn) {
		const PictureToMake source {main.view, from, main.source_flags | 16u, slot->wanted.look};
		if (by_pass) {
			m_compute->Record(cmd, source, slot->view, m_made.size, shown, hdr);
		} else {
			m_pass->Draw(cmd, &source, slot->view, m_made.size, shown, true);
		}
	}
	if (over.frame != nullptr) {
		auto& layer = *over.frame;
		layer.EnsureView(m_graphics);
		layer.Transit(cmd, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		drawn_so_far();
		const PicturePass::Source source {layer.view, {layer.image.extent.width, layer.image.extent.height}, layer.source_flags | (over.premultiplied_alpha ? 1u : 0u), slot->wanted.look};
		m_pass->Draw(cmd, &source, slot->view, m_made.size, shown, false);
		if (main.mark.Is()) { // (once more, over what the title laid on the picture)
			drawn_so_far();
			Fkat::Draw(cmd, slot->view, {{0, 0}, {shown.width, shown.height}}, hdr ? 4u : 0u, main.mark, Fkat::Part::Blocks);
		}
	}
	slot->facts.flat_width  = shown.width;
	slot->facts.flat_height = shown.height;
	m_screen_done           = std::max(m_screen_done, main.serial);
	m_ask.Over();
	(by_pass ? s_by_pass : s_drawn).fetch_add(1, std::memory_order_relaxed);
	Finish(cmd, *slot, scheduler, by_pass);
}

void PictureSource::Shown(uint64_t serial, double at) {
	if (m_tells_due.load(std::memory_order_relaxed)) {
		m_due.Note(serial, Picture::ToUs(at));
	}
	if (!m_holds.load(std::memory_order_relaxed)) {
		return;
	}
	std::lock_guard lock(m_mutex);
	const auto      held = [this](int i) {
        const auto& one = m_slots[static_cast<size_t>(i)];
        if (one.hold) {
            NotSent(one.facts.frame, "replaced");
        }
        return one.hold;
	};
	bool            more = false;
	for (int i = 0; i < Coder::SLOTS; i++) {
		auto& slot = m_slots[static_cast<size_t>(i)];
		if (!m_waiting.Has(i) || !slot.hold) {
			continue;
		}
		if (slot.serial != serial) {
			more = true;
			continue;
		}
		m_waiting.Drop(i, held);
		slot.hold     = false;
		slot.ready_us = NowUs(); // (until now it was before its time)
		m_news.notify_all();
	}
	m_holds = more; // (one that was dropped here counts once more: it is only looked for in vain)
}

void PictureSource::Eyes(CommandBuffer& command, Presenter::Frame* frame, bool flat, const Vr::DrawnFor& drawn) {
	if (!m_open || !m_two_eyes) {
		return;
	}
	const auto now = NowUs();
	m_eyes_at      = now;
	const Size from = frame != nullptr ? Size {frame->image.extent.width, frame->image.extent.height} : Size {};
	{
		const uint32_t   rate = m_eyes_rate.Step(now);
		std::unique_lock lock(m_offer_mutex);
		const Size       eyes  = frame != nullptr && !flat ? from : m_eyes;
		const bool       other = m_eyes != eyes || m_rate != rate;
		m_eyes                 = eyes;
		m_rate                 = rate;
		lock.unlock();
		if (other) {
			Say();
		}
	}
	std::lock_guard lock(m_mutex);
	const auto      wanted = m_open ? m_session.NextPicture(now) : KytyLink::PictureWanted {};
	if (wanted.connection == 0 || (!wanted.eyes && !flat)) { // (that the title is in VR now is still on its way to the app)
		return;
	}
	auto& scheduler = command.GetContext().GetCommandScheduler();
	// A title draws the eyes with more than 8 bits a colour. (Black has none of its own: what is there stays.)
	const bool fine = m_settings.fine && wanted.fine && (frame != nullptr ? HasFineColour(frame->image.format) : m_made.fine);
	Slot*      slot = Take(wanted, fine, scheduler.GetMasterSemaphore());
	if (slot == nullptr) {
		return;
	}
	slot->ready_us = now;
	slot->hold     = false;
	m_title_sdr    = true;
	m_tells_due    = false; // (a headset's runtime says when)
	const auto cmd = command.Handle();
	auto&      f   = slot->facts;
	if (frame == nullptr) {
		Begin(cmd, *slot);
		m_pass->Draw(cmd, nullptr, slot->view, m_made.size, m_made.size, true);
		(flat ? f.flat_width : f.eye_width)   = flat ? m_made.size.width : m_made.size.width / 2;
		(flat ? f.flat_height : f.eye_height) = m_made.size.height;
	} else {
		const Size shown = FitInside(from, m_made.size, !flat);
		frame->EnsureView(m_graphics);
		frame->Transit(cmd, vk::ImageLayout::eShaderReadOnlyOptimal, vk::AccessFlagBits2::eShaderRead);
		Begin(cmd, *slot);
		const PicturePass::Source source {frame->view, from, frame->source_flags | 16u, slot->wanted.look};
		m_pass->Draw(cmd, &source, slot->view, m_made.size, shown, true);
		(flat ? f.flat_width : f.eye_width)   = flat ? shown.width : shown.width / 2;
		(flat ? f.flat_height : f.eye_height) = shown.height;
		if (!flat && drawn.tables != nullptr) {
			slot->tables = Tables(*drawn.tables);
			f.columns    = static_cast<uint32_t>(drawn.tables->columns[0].size());
			f.rows       = static_cast<uint32_t>(drawn.tables->rows[0].size());
		}
	}
	const auto& [pose, optics, state, motion] = drawn.reading;
	const KytyLink::Pose   head {.orientation = {pose.orientation[0], pose.orientation[1], pose.orientation[2], pose.orientation[3]},
	                             .position    = {pose.position[0], pose.position[1], pose.position[2]}};
	const KytyLink::Lenses lenses {.out = optics.out, .in = optics.in, .top = optics.top, .bottom = optics.bottom, .eye_offset_m = optics.eye_offset_m};
	f.headset_state = state;
	if (pose.valid && KytyLink::IsRight(head)) {
		f.head = head;
	}
	if (KytyLink::IsRight(lenses)) {
		f.lenses = lenses;
	}
	Finish(cmd, *slot, scheduler);
}

void PictureSource::NoEyes() {
	m_eyes_at = 0;
	Wake(); // (Serve says it)
}

// ---- The app's thread

bool PictureSource::WaitFor(MasterSemaphore& semaphore, uint64_t tick) const {
	for (int i = 0; i < 20000; i++) {
		semaphore.Refresh();
		if (semaphore.IsFree(tick)) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::microseconds(100));
	}
	return false; // the title may be ending
}

// Nothing more is recorded into the images (m_made is none), and what was has been carried out. False: the GPU does not get there.
bool PictureSource::Rest() {
	std::array<std::pair<MasterSemaphore*, uint64_t>, Coder::SLOTS> last {};
	{
		std::lock_guard lock(m_mutex);
		m_made   = {};
		m_held   = -1;
		m_waiting.Drop(-1, [this](int i) {
			NotSent(m_slots[static_cast<size_t>(i)].facts.frame, "gone");
			return true;
		});
		for (size_t i = 0; i < last.size(); i++) {
			last[i] = {m_slots[i].semaphore, m_slots[i].tick};
		}
	}
	for (const auto& [semaphore, tick]: last) {
		if (semaphore != nullptr && !WaitFor(*semaphore, tick)) {
			return false;
		}
	}
	for (auto& slot: m_slots) {
		slot.semaphore = nullptr;
	}
	return true;
}

void PictureSource::FreeViews() {
	for (auto& slot: m_slots) {
		m_graphics.device.destroyImageView(slot.view, nullptr);
		slot.view = nullptr;
	}
}

void PictureSource::NoFullColour(const char* why) {
	{
		std::lock_guard lock(m_offer_mutex);
		m_no_full = true;
	}
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: {} for full colour: the app gets its pictures in 4:2:0\n", why));
	Say();
}

PictureSource::Served PictureSource::MakeImages(const Kind& kind, std::string& why) {
	const Size size = kind.size;
	if (!Rest()) {
		return Served::Nothing; // (it is wanted again)
	}
	if (m_pass == nullptr || m_pass->Hdr() != kind.hdr || m_pass->Fine() != kind.fine) { // (nobody draws with these now: there are no images)
		auto            pass = std::make_unique<PicturePass>(m_graphics, kind.hdr, kind.fine);
		std::lock_guard lock(m_mutex);
		m_postfx.reset();
		m_pass.swap(pass);
	}
	if (!m_pass->IsRight()) {
		why = "No memory";
		return Served::NoRoom;
	}
	FreeViews();
	std::string lack; // (`why` is for the app that goes: smaller ones may do)
	const auto  made = m_coder.Make(size.width, size.height, kind.hdr, kind.fine, kind.full, Images(), lack);
	if (made == Coder::Made::Cannot && kind.fine) { // (8 may do)
		LOGF("KytyLink: %s with 10 bits a colour: the app gets 8\n", lack.c_str());
		std::lock_guard lock(m_mutex);
		m_no_fine = true;
		return Served::Nothing;
	}
	if (made == Coder::Made::Cannot) {
		why = lack;
		return Served::CannotCode;
	}
	bool ok = made == Coder::Made::Yes;
	for (size_t i = 0; ok && i < m_slots.size(); i++) {
		vk::ImageViewCreateInfo view {};
		view.image            = m_slots[i].image.image;
		view.viewType         = vk::ImageViewType::e2D;
		view.format           = Coder::Format(kind.hdr, kind.fine);
		view.subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		ok                    = m_graphics.device.createImageView(&view, nullptr, &m_slots[i].view) == vk::Result::eSuccess;
	}
	if (ok) {
		LOGF("KytyLink: pictures of %ux%u%s in %s\n", size.width, size.height, kind.hdr ? " in HDR," : kind.fine ? " with 10 bits a colour," : ",", kind.full ? "4:4:4" : "4:2:0");
	}
	{
		std::lock_guard lock(m_mutex), offered(m_offer_mutex);
		if (ok) {
			m_made = kind;
			m_ask.Wish();
			m_most.Made();
			return Served::Nothing;
		}
		if (kind.fine) { // (the coder's planes are twice as large with it)
			m_no_fine = true; // (under m_mutex)
			LOGF("KytyLink: no memory for 10 bits a colour: the app gets 8\n");
			return Served::Nothing;
		}
		m_refused = kind;
		if (!kind.full && !m_most.Refused(size)) {
			why = lack.empty() ? "No memory" : lack;
			return Served::NoRoom;
		}
	}
	if (kind.full) {
		NoFullColour("no memory");
		return Served::Nothing;
	}
	Log::WriteToConsoleAndLog(fmt::format("KytyLink: no memory for pictures of {}x{}: smaller ones are tried\n", size.width, size.height));
	Say();
	return Served::Nothing;
}

void PictureSource::Open(uint32_t connection, const KytyLink::AppCan& app, const KytyLink::Agreement& agreed) {
	m_connection = connection;
	m_failed     = 0;
	m_sent_at    = NowUs();
	m_coded = m_code_us = m_code_most_us = m_wait_us = 0;
	m_missed = m_missed_before = 0;
	m_missed_lately            = 0;
	m_missed_from              = m_sent_at;
	m_two_eyes                           = app.two_eyes && m_settings.eyes;
	m_eyes_at                            = 0;
	if (m_settings.by_pass && m_compute == nullptr) { // (nobody draws for an app yet)
		if (PictureCompute::Takes(m_graphics, Coder::Format(false, false)) && PictureCompute::Takes(m_graphics, Coder::Format(true, false))) {
			auto            compute = std::make_unique<PictureCompute>(m_graphics);
			std::lock_guard lock(m_mutex);
			if (compute->IsRight()) {
				m_compute = std::move(compute);
			}
		}
		static std::atomic_bool told {false};
		if (m_compute == nullptr && !told.exchange(true)) { // (the next app's are, too)
			Log::WriteToConsoleAndLog("KytyLink: the app's pictures are drawn: this GPU or driver cannot make them by a compute pass (KYTY_KYTYLINK_PASS)\n");
		}
	}
	m_by_pass = m_compute != nullptr;
	{
		std::lock_guard lock(m_mutex), offered(m_offer_mutex);
		m_most        = {};
		m_no_full     = false;
		m_no_fine     = false;
		m_refused     = {};
		m_need        = {{agreed.width, agreed.height}, agreed.colour == KytyLink::Colour::Hdr10, false, KytyLink::IsFullColour(agreed.codec)};
		m_screen_done = m_screen_asked = 0;
		m_effects     = true;
		m_open        = true;
	}
	Say();
}

PictureSource::Served PictureSource::Serve(std::string& why) {
	Kind need;
	int  index = -1;
	if (const auto now = NowUs(); now - m_missed_from >= 1000000) {
		const uint64_t missed = m_missed;
		m_missed_lately       = static_cast<uint32_t>(missed - std::exchange(m_missed_before, missed));
		m_missed_from         = now;
	}
	{
		std::unique_lock lock(m_mutex);
		m_news.wait_for(lock, std::chrono::milliseconds(100), [this] { return m_wake || m_need != Kind {} || MayGo(); });
		m_wake = false;
		need   = std::exchange(m_need, {});
		if (need == Kind {} && MayGo()) {
			// (the title may have recorded two or three pictures before the GPU has finished the first)
			const auto turn = m_waiting.Next([this](int i) {
				auto& slot = m_slots[static_cast<size_t>(i)];
				slot.semaphore->Refresh();
				return !slot.hold && slot.semaphore->IsFree(slot.tick);
			});
			index = m_held = turn.image;
			m_missed += turn.passed;
			for (uint32_t i = 0; i < turn.passed; i++) {
				NotSent(m_slots[static_cast<size_t>(turn.lost[i])].facts.frame, "passed");
			}
		}
	}
	if (!EyesNow()) {
		std::unique_lock lock(m_offer_mutex);
		if (m_eyes != Size {}) { // the title has left the headset
			m_eyes = {};
			lock.unlock();
			Say();
			m_ask.Wish();
		}
	}
	if (need != Kind {}) {
		return MakeImages(need, why);
	}
	if (index < 0) {
		if (NowUs() - m_sent_at > QUIET_US) {
			m_sent_at = NowUs();
			m_ask.Again();
		}
		return Served::Nothing;
	}
	auto&                 slot = m_slots[static_cast<size_t>(index)]; // (this thread's while it is m_held)
	KytyLink::CoderOutput coded;
	const auto            looked = NowUs();
	bool                  ok     = WaitFor(*slot.semaphore, slot.tick);
	if (ok) {
		// The commands may be recorded long before the GPU has drawn the title's frame, by two or three frames when it is the limit. That is the title's
		// time and not this one's: the picture is ready when the wait ends. Without a wait it is not known when that was, and all the time since counts.
		const auto begun = NowUs();
		if (begun - looked > READY_US) {
			slot.ready_us = begun;
		}
		m_wait_us += begun - looked;
		ok               = m_coder.Code(index, slot.wanted.bytes, slot.wanted.most_packet, coded);
		const auto now   = NowUs();
		m_failed         = ok ? 0 : m_failed + 1;
		if (ok) {
			slot.facts.code_us = static_cast<uint32_t>(now - slot.ready_us);
			slot.facts.due_us  = slot.wanted.due_times ? m_due.Of(slot.serial) : std::nullopt; // (none when it goes out before the display has it: the app shows it as it comes)
			m_sent_at          = now;
			KytyLink::Replaced replaced;
			const auto         sent = m_session.SendPicture(now, slot.wanted, slot.facts, slot.tables, coded, &replaced);
			if (Fkat::On()) {
				if (sent == KytyLink::PictureSent::Yes) {
					Picture::Control::ThePaceLog().Words('K', "%" PRIu64 " %zu %.6f %.3f %.3f", slot.facts.frame, coded.bytes.size(), static_cast<double>(slot.ready_us) * 1e-6,
					                                     static_cast<double>(begun - looked) * 1e-3, static_cast<double>(now - begun) * 1e-3);
				} else {
					NotSent(slot.facts.frame, sent == KytyLink::PictureSent::NoRoom ? "no-room" : sent == KytyLink::PictureSent::Nobody ? "gone" : "failed");
				}
				if (replaced.frame != 0) {
					NotSent(replaced.frame, replaced.by_network ? "network" : "crowded");
				}
			}
			if (sent == KytyLink::PictureSent::Wrong && !std::exchange(m_told, true)) {
				Log::WriteToConsoleAndLog("KytyLink: a picture was not taken: its facts or packets cannot be\n");
			}
			m_code_us += now - begun; // (the coder alone)
			m_code_most_us = std::max(m_code_most_us, now - begun);
			if (++m_coded % 3600 == 0) {
				LOGF("KytyLink: %llu pictures, coding takes %.2f ms on average, %.2f at most; before that %.2f ms for the title's frame\n", static_cast<unsigned long long>(m_coded),
				     static_cast<double>(m_code_us) / 3600000.0, static_cast<double>(m_code_most_us) / 1000.0, static_cast<double>(m_wait_us) / 3600000.0);
				m_code_us = m_code_most_us = m_wait_us = 0;
			}
		}
	}
	m_missed += ok ? 0 : 1;
	if (!ok) {
		NotSent(slot.facts.frame, "failed");
	}
	{
		std::lock_guard lock(m_mutex);
		m_held = -1;
	}
	if (m_failed >= MOST_FAILED && KytyLink::IsFullColour(slot.wanted.codec)) { // (PyroWave takes a part of its memory with the first picture)
		m_failed = 0;
		NoFullColour("PyroWave fails");
		return Served::Nothing;
	}
	if (m_failed >= MOST_FAILED && slot.facts.bits > KytyLink::USUAL_BITS) { // (likewise: its planes are twice as large)
		m_failed = 0;
		LOGF("KytyLink: PyroWave fails with 10 bits a colour: the app gets 8\n");
		std::lock_guard lock(m_mutex);
		m_no_fine = true;
		return Served::Nothing;
	}
	if (m_failed >= MOST_FAILED) {
		why = "No pictures";
		return Served::CannotCode;
	}
	return ok ? Served::Yes : Served::Nothing;
}

void PictureSource::Wake() {
	{
		std::lock_guard lock(m_mutex);
		m_wake = true;
	}
	m_news.notify_all();
}

void PictureSource::Refresh() {
	m_ask.Wish();
	Wake();
}

void PictureSource::End() {
	std::lock_guard lock(m_mutex);
	m_postfx.reset();
}

void PictureSource::Close() {
	m_open      = false;
	m_two_eyes  = false;
	m_tells_due = false;
	m_ask.Over();
	{
		std::lock_guard lock(m_offer_mutex);
		m_eyes    = {};
		m_most    = {};
		m_no_full = false;
	}
	Say();
	if (Rest()) { // (else it stays, for the next app or the end)
		FreeViews();
		m_coder.Close(Images());
		m_pass.reset();
		m_postfx.reset();
		m_by_pass = false;
		std::lock_guard lock(m_mutex); // (one that has seen m_open just before may still ask for it)
		m_compute.reset();
	}
}

} // namespace Libs::Link
