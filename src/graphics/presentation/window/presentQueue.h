// Which queue shows the pictures (KYTY_PRESENT_QUEUE), as far as it can be said without a device.
#pragma once
#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/picture/control/fallbackReasons.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace Libs::Graphics {

inline constexpr uint32_t kNoQueueFamily = static_cast<uint32_t>(-1);

// The first family whose queues compute, do not draw and can show pictures (`presents(family)`): on the BC-250 the one of the compute rings, which run beside the graphics
// ring. kNoQueueFamily: there is none, and everything stays on the graphics queue.
template <class Presents>
[[nodiscard]] uint32_t PresentQueueFamily(std::span<const vk::QueueFamilyProperties> families, Presents&& presents) {
	for (uint32_t family = 0; family < families.size(); family++) {
		const auto flags = families[family].queueFlags;
		if (families[family].queueCount != 0 && (flags & vk::QueueFlagBits::eCompute) && !(flags & vk::QueueFlagBits::eGraphics) && presents(family)) return family;
	}
	return kNoQueueFamily;
}

// KYTY_PRESENT_QUEUE_HIGH=1: the queue asks for a higher priority than any other. Off: it keeps pictures coming beside work that fills all compute units, but the same pass took
// 0.8 ms in place of 0.2 there with PPSA21564, for a reason not known, and the generated pictures were ready 3 ms later. kytyps5-run.sh and Decky's plugin read it the same way.
[[nodiscard]] inline bool HighPriorityAsked(const char* value) {
	return value != nullptr && value[0] != '\0' && !(value[0] == '0' && value[1] == '\0');
}

// Why the presenter runs at normal priority though a higher one was asked for, for the player's notice; None: none was asked for, or it has it.
struct HighPriority {
	bool       asked   = false; // HighPriorityAsked
	bool       own     = false; // KYTY_PRESENT_QUEUE is on
	bool       queue   = false; // the device has a queue for it
	bool       offered = false; // the driver knows VK_KHR_global_priority
	vk::Result made    = vk::Result::eSuccess; // the device with it
};
[[nodiscard]] inline Picture::Control::Because NoHighPriority(const HighPriority& h) {
	using Picture::Control::Because;
	if (!h.asked) return Because::None;
	if (!h.own) return Because::GameQueue;
	if (!h.queue) return Because::NoQueue;
	if (!h.offered) return Because::NotOffered;
	if (h.made == vk::Result::eErrorNotPermitted) return Because::NoRight;
	return h.made == vk::Result::eSuccess ? Because::None : Because::DriverRefused;
}

// Why a picture is drawn, on the graphics queue, and does not go by the compute pass.
enum class WhyDrawn : uint8_t { Not, OwnQueue, Display, NoPicture, SecondBus, PostEffects, Marks, MarksFormat, Taken, Menu, Headset, Panel, Follows, Count };
[[nodiscard]] inline const char* Name(WhyDrawn why) {
	switch (why) {
		case WhyDrawn::OwnQueue: return "the own queue is left for now";
		case WhyDrawn::Display: return "the display's images take no compute pass";
		case WhyDrawn::NoPicture: return "there is no picture";
		case WhyDrawn::SecondBus: return "the title lays a second picture over it";
		case WhyDrawn::PostEffects: return "effects of the Picture tab";
		case WhyDrawn::Marks: return "KYTY_FKAT's marks are drawn";
		case WhyDrawn::MarksFormat: return "KYTY_FKAT's marks are drawn: no compute pass writes this format here";
		case WhyDrawn::Taken: return "KytyLink's app gets it by draws";
		case WhyDrawn::Menu: return "a menu or a notice";
		case WhyDrawn::Headset: return "a headset gets Kyty's overlay";
		case WhyDrawn::Panel: return "the performance overlay has no image of its own";
		case WhyDrawn::Follows: return "those for the display are drawn";
		case WhyDrawn::Not:
		case WhyDrawn::Count: break;
	}
	return "";
}

// What one picture needs. By the compute pass goes a picture alone, with the performance overlay's panel at most; the rest is drawn, on the graphics queue.
struct PictureNeeds {
	bool own_queue  = false; // the presenter has one, and has not left it (OwnQueueWatch)
	bool storage    = false; // the display's images can be written by a compute shader
	bool picture    = false; // there is one
	bool second_bus = false, post_effects = false, marks = false; // drawn over it, or into it
	bool marks_format = false; // with marks: a compute pass was asked for, and cannot write the format
	bool taken        = false; // KytyLink's app gets it too, by draws
};
// The first reason there is.
[[nodiscard]] inline WhyDrawn NeedsDraws(const PictureNeeds& n) {
	return !n.own_queue ? WhyDrawn::OwnQueue : !n.storage ? WhyDrawn::Display : !n.picture ? WhyDrawn::NoPicture : n.second_bus ? WhyDrawn::SecondBus
	       : n.post_effects ? WhyDrawn::PostEffects : n.marks ? (n.marks_format ? WhyDrawn::MarksFormat : WhyDrawn::Marks) : n.taken ? WhyDrawn::Taken : WhyDrawn::Not;
}
[[nodiscard]] inline bool ByComputePass(const PictureNeeds& n) { return NeedsDraws(n) == WhyDrawn::Not; }

// KYTY_PRESENT_DETOUR_NEEDS=1: what a generator runs on the graphics queue waits there for the pictures that it touches alone, and not for all that the presenter gave its own queue before it
// (CommandScheduler::Behind). `alternate`, for a test: off and on in turn, kEach seconds each, so that both are seen in the same scene and state of the title. Off by default.
class DetourNeeds {
public:
	explicit DetourNeeds(const char* value)
	    : m_on(value != nullptr && std::string_view(value) == "1"), m_alternates(value != nullptr && std::string_view(value) == "alternate") {}
	[[nodiscard]] bool Alternates() const { return m_alternates; }
	[[nodiscard]] bool At(double now) {
		if (!m_alternates) return m_on;
		if (m_since < 0) m_since = now;
		return static_cast<uint64_t>((now - m_since) / kEach) % 2 == 1;
	}
	static constexpr double kEach = 5;

private:
	const bool m_on, m_alternates;
	double     m_since = -1;
};

// Where the picture for KytyLink's app is recorded when one for the display is. Drawn, in the same commands. By the compute pass, in a submission of its own behind the display's and behind the
// call that shows it: what is in front of either on that queue is waited for, and the display is not to wait for the app's picture. `ahead`: the title's frame before the GPU has made it; the app
// gets that one by Presenter::Stream.
enum class ForApp : uint8_t { Not, WithIt, BehindIt };
[[nodiscard]] inline ForApp WhereForApp(bool pass, bool picture, bool ahead, bool app_by_pass) {
	return !picture || ahead ? ForApp::Not : !pass ? ForApp::WithIt : app_by_pass ? ForApp::BehindIt : ForApp::Not;
}

// The title's frames go to the app in their order, although some are recorded ahead, behind their copy, and others only when they are finished: none goes ahead of one that waits for that.
class StreamOrder {
public:
	void               Waits(uint64_t serial) { m_waits = serial > m_waits ? serial : m_waits; }
	void               Went(uint64_t serial) { m_went = serial > m_went ? serial : m_went; }
	[[nodiscard]] bool MayGoAhead() const { return m_waits <= m_went; } // (one whose flip is gone never goes; the next that is finished ends the wait for it)

private:
	uint64_t m_waits = 0, m_went = 0;
};

// What the copy of the title's display buffer into a frame needs. A copy of the same bits goes by any queue.
struct CopyNeeds {
	bool headset    = false; // a headset's picture is put together by draws
	bool other_bits = false; // the frame has another format: a blit
	bool marks      = false, marks_format = false; // drawn into it; as in PictureNeeds
	bool follows    = false; // the presenter draws: the copy stays on its queue (CopyRoute)
};
enum class WhyCopyDrawn : uint8_t { Not, Headset, OtherBits, Marks, MarksFormat, Follows, Compression, Shares, Count };
[[nodiscard]] inline const char* Name(WhyCopyDrawn why) {
	switch (why) {
		case WhyCopyDrawn::Headset: return "a headset's picture";
		case WhyCopyDrawn::OtherBits: return "another format";
		case WhyCopyDrawn::Marks: return "KYTY_FKAT's marks are drawn";
		case WhyCopyDrawn::MarksFormat: return "KYTY_FKAT's marks are drawn: no compute pass writes this format here";
		case WhyCopyDrawn::Follows: return "the presenter draws";
		case WhyCopyDrawn::Compression: return "compression that only that queue undoes";
		case WhyCopyDrawn::Shares: return "in the same commands as something that is drawn";
		case WhyCopyDrawn::Not:
		case WhyCopyDrawn::Count: break;
	}
	return "";
}
// `dcc`: the title's colour compression that the buffer is read with, null: none. In a layout that the texture unit cannot read the driver has the colour block undo it first,
// and it leaves that step out without a word on a queue that does not draw (RADV with patch 0009, ac_bc250_kyty_dcc_texture_readable).
[[nodiscard]] inline WhyCopyDrawn CopyNeedsGraphics(const CopyNeeds& n, const NativeGpu::NativeDisplayDcc* dcc) {
	return n.headset ? WhyCopyDrawn::Headset : n.other_bits ? WhyCopyDrawn::OtherBits : n.marks ? (n.marks_format ? WhyCopyDrawn::MarksFormat : WhyCopyDrawn::Marks) : n.follows ? WhyCopyDrawn::Follows
	       : dcc != nullptr && NativeGpu::DisplayDccNeedsColourBlock(*dcc) ? WhyCopyDrawn::Compression : WhyCopyDrawn::Not;
}
[[nodiscard]] inline bool CopyOnGraphics(const CopyNeeds& n, const NativeGpu::NativeDisplayDcc* dcc) { return CopyNeedsGraphics(n, dcc) != WhyCopyDrawn::Not; }

} // namespace Libs::Graphics
