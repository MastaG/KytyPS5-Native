#include "graphics/picture/run/callsInFrame.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "graphics/picture/adapters/pssr/packetRoute.h"
#include "graphics/picture/base/base.h"
#include "graphics/picture/control/settings.h"
#include "graphics/picture/gpu/call.h"
#include "graphics/picture/upscale/inFrame.h"
#include "graphics/picture/upscale/session.h"

namespace Picture::Run {

void CallsInFrame::LastAnswered() {
	const auto call = std::exchange(last_, nullptr);
	if (call == nullptr) return;
	if (call->answer.kind != Gpu::CallAnswer::Kind::Taken) { // (its history has a hole then, and the plain scaling stands in its place)
		upscaler_.BeginHistory();
		Refused("its commands: " + call->answer.Text());
		return;
	}
	in_a_row_.Taken();
	if (std::exchange(told_run_, last_run_) == last_run_) return;
	const Size output = upscaler_.PacketOutput();
	LogJson("{\"event\":\"in_frame_runs\",\"upscaler\":\"%s\",\"invocation\":%llu,\"render\":[%u,%u],\"makes\":[%u,%u],\"output\":[%u,%u]}",
	        Control::UpscalerName(upscaler_.Session().Now().kind), static_cast<unsigned long long>(last_frame_), last_render_.w, last_render_.h, last_makes_.w,
	        last_makes_.h, output.w, output.h);
}

void CallsInFrame::Refused(const std::string& why) {
	if (tell_refused_()) LogJson("{\"event\":\"in_frame_refused\",\"why\":\"%s\"}", why.c_str());
	if (!upscaler_.Session().Running() || !in_a_row_.Refused()) return;
	in_a_row_.Taken();
	upscaler_.Session().EndInFrame("it could not make " + std::to_string(Upscale::RefusedInARow::kMost) + " pictures in a row (" + why + ")");
}

Adapters::Pssr::Reason CallsInFrame::Take(const Upscale::Recorded& recorded, uint64_t frame, Size render, double ms, std::shared_ptr<Gpu::Call>* call) {
	using Adapters::Pssr::Reason;
	using Answer = Upscale::Recorded::Answer;
	std::erase(withdrawn_, frame);
	auto& server = *upscaler_.InFrame();
	if (recorded.answer == Answer::Ready) {
		const auto& reach = server.MayTouch();
		*call = std::make_shared<Gpu::Call>(Gpu::Call {.va = recorded.address, .dwords = recorded.dwords, .writes = reach.writes, .library = reach.library, .instead = {}, .behind = {}, .answer = {}});
		last_        = *call;
		last_frame_  = frame;
		last_run_    = upscaler_.Session().Now().generation;
		last_render_ = render;
		last_makes_  = server.Leaves().size;
		Count(ms);
		return Reason::None;
	}
	server.Passed(frame, false); // (a translation that was thrown away may have left the frame commands)
	switch (recorded.answer) {
		case Answer::Ready:
		case Answer::Busy: Refused(recorded.error); return Reason::Busy; // (once is a slow GPU; again and again its frames' ends do not come, and nothing else would say so)
		case Answer::Refused: Refused(recorded.error); return Reason::Refused;
		case Answer::Broken: upscaler_.Session().EndInFrame(recorded.error); break;
		case Answer::NotRunning: break; // (a stop has come between)
	}
	return Reason::Unavailable;
}

void CallsInFrame::Count(double ms) {
	constexpr uint32_t kEvery = 1800;
	times_.sum += ms;
	times_.longest = std::max(times_.longest, ms);
	if (++times_.calls < kEvery) return;
	LogJson("{\"event\":\"in_frame\",\"calls\":%u,\"cpu_ms_mean\":%.3f,\"cpu_ms_max\":%.3f}", times_.calls, times_.sum / times_.calls, times_.longest);
	times_ = {};
}

void CallsInFrame::TakenBack(uint64_t frame) {
	if (upscaler_.InFrame() == nullptr) return;
	if (last_frame_ == frame) last_ = nullptr;
	withdrawn_.push_back(frame);
}
void CallsInFrame::BufferEnds() {
	for (const uint64_t frame: std::exchange(withdrawn_, {})) upscaler_.InFrame()->Passed(frame, false);
}

void CallsInFrame::Passed(uint64_t frame, bool reached) {
	auto* const server = upscaler_.InFrame();
	if (server == nullptr) return;
	if (!reached) {
		given_up_.push_back(frame);
		return;
	}
	std::erase_if(given_up_, [&](uint64_t before) {
		if (before < frame) server->Passed(before, false);
		return before <= frame;
	});
	server->Passed(frame, true);
}

} // namespace Picture::Run
