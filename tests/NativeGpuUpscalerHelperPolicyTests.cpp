// The rules of the upscaler helper's life (upscaler/helperPolicy.h): pure, so it runs everywhere.
#include "graphics/native_gpu/upscaler/helperPolicy.h"
#include "graphics/picture/upscale/sessionState.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

using namespace NativeUpscaler::HelperPolicy;

int g_checks = 0;
void Check(bool value, const char* message) {
	g_checks++;
	if (!value) {
		std::fprintf(stderr, "NativeGpuUpscalerHelperPolicyTests: failed: %s\n", message);
		std::abort();
	}
}

void TestStop() {
	for (int state = -1; state <= 2; state++) Check(StopStep(false, state) == Stop::Keep, "no stop asked: nothing done");
	Check(StopStep(true, 1) == Stop::Keep, "asked during a start: kept until the start has ended");
	Check(StopStep(true, 2) == Stop::Check, "a running helper is stopped");
	Check(StopStep(true, 0) == Stop::Clear && StopStep(true, -1) == Stop::Clear, "nothing runs: the request is over");
	Check(StopNeeded(true, 1) && StopNeeded(true, 2), "a change stops a running helper and one that is starting");
	Check(!StopNeeded(true, 0) && !StopNeeded(true, -1) && !StopNeeded(false, 2), "nothing to stop, or nothing changed");
}

void TestStarting() {
	Check(Starting(true, true, 1, false, -1) && Starting(true, true, 0, false, -1), "starting, or about to");
	Check(Starting(true, true, 2, false, -1) && !Starting(true, true, 2, false, 0), "until its first frame");
	Check(Starting(true, true, 2, true, 0), "a restart");
	Check(!Starting(true, true, -1, false, -1), "a failed start is over");
	Check(!Starting(true, false, 0, false, -1) && !Starting(false, true, 0, false, -1), "stopped after an error, or not wanted");
}

void TestNames() {
	using NativeUpscaler::UpscalerKind;
	Check(std::strcmp(HelperName(UpscalerKind::HlxDlss), "hlx_dlss_e") == 0, "the word hlx_vulkan.cpp compares");
	Check(std::strcmp(HelperName(UpscalerKind::Hlx), "hlx_dlss_e") != 0 && std::strcmp(HelperName(UpscalerKind::HlxFull), "hlx_dlss_e") != 0,
	      "FSR 4 never takes the DLSS route");
}

// picture/upscale/sessionState.h says in one Machine what nativeUpscaler.cpp keeps in these four flags. The two are led through every event
// in every state they can reach, and have to say the same throughout.
namespace Session = Picture::Upscale;
struct Flags {
	int         state      = 0;     // g_run.state
	bool        healthy    = true;  // g_hlx_healthy
	bool        stop_asked = false; // g_hlx_retire
	int         backend    = -1;    // g_hlx_backend
	friend bool operator==(const Flags&, const Flags&) = default;
};
Flags AsFlags(const Session::Machine& m) {
	using Session::Phase;
	Flags f;
	switch (m.phase) {
		case Phase::Off: f.state = 0; break;
		case Phase::Starting: f.state = 1; break;
		case Phase::Running:
		case Phase::Draining:
		case Phase::Stopping: f.state = 2; break;
		case Phase::Failed: f.state = m.failed == Session::FailedAt::Start ? -1 : 0; break; // (after a failed frame the helper is stopped: none)
	}
	f.healthy    = m.failed != Session::FailedAt::Frame;
	f.stop_asked = m.stop_asked || m.phase == Phase::Draining || m.phase == Phase::Stopping;
	f.backend    = m.proven ? 0 : -1;
	return f;
}
// What nativeUpscaler.cpp does to its flags.
void Apply(Flags& f, Session::Event e) {
	using Session::Event;
	switch (e) {
		case Event::StartAsked: // Decide, DeviceReady
			if (f.healthy && !f.stop_asked && f.state == 0) f.state = 1;
			break;
		case Event::StopAsked: // ApplySettings
			if (StopNeeded(true, f.state)) f.stop_asked = true;
			break;
		case Event::NewAttempt: // ApplySettings
			f.healthy = true;
			if (f.state == -1) f.state = 0;
			break;
		case Event::StartDone: f.state = 2; break;    // DeviceReady's thread
		case Event::StartFailed: f.state = -1; break; // the same
		case Event::FrameOk: f.backend = 0; break;    // Worker
		case Event::FrameFailed:                      // Worker
			f.healthy    = false;
			f.stop_asked = true;
			break;
		case Event::Drained: Check(StopStep(f.stop_asked, f.state) == Stop::Check, "the worker stops the helper then"); break;
		case Event::StopDone: // TeardownHlx
			f.backend    = -1;
			f.state      = 0;
			f.stop_asked = false;
			break;
	}
	if (StopStep(f.stop_asked, f.state) == Stop::Clear) { // MaybeRetireHlx, each 100 ms
		if (f.state == -1) f.state = 0;
		f.stop_asked = false;
	}
}
void TestSessionSaysTheSame() {
	using Session::Event;
	using Session::Phase;
	constexpr Event kEvents[] = {Event::StartAsked, Event::StopAsked, Event::NewAttempt, Event::StartDone, Event::StartFailed,
	                             Event::FrameOk, Event::FrameFailed, Event::Drained, Event::StopDone};
	std::vector<Session::Machine> seen {Session::Machine {}};
	for (size_t at = 0; at < seen.size(); at++) {
		const Session::Machine from = seen[at];
		const Flags            f    = AsFlags(from);
		for (const bool wanted: {false, true}) {
			Check(Session::Busy(from, wanted) == Starting(wanted, f.healthy, f.state, f.stop_asked, f.backend), "Busy is Starting");
			Check(Session::StopNeeded(from, wanted) == StopNeeded(wanted, f.state), "StopNeeded");
			Check(Session::GameUpscales(from, wanted) == (!wanted || !f.healthy || f.state == -1), "GameUpscales is Decide's test before PoolPromoteAsync");
		}
		Check(StopStep(f.stop_asked, f.state) == (from.phase == Phase::Draining || from.phase == Phase::Stopping ? Stop::Check : Stop::Keep),
		      "a stop that has to be carried out is a phase");
		Check(Session::Admits(from) == (f.healthy && !f.stop_asked && f.state == 2), "Admits is Decide's test");
		Check(Session::MayStart(from) == (f.healthy && !f.stop_asked && f.state == 0), "MayStart is Decide's and DeviceReady's test");
		for (const Event e: kEvents) {
			Session::Machine m = from;
			if (Session::Step(m, e, m.generation) == Session::Act::Unexpected) continue; // (nobody could say it then)
			Flags after = f;
			Apply(after, e);
			Check(AsFlags(m) == after, "the same after every event");
			m.generation = 0;
			if (std::find(seen.begin(), seen.end(), m) == seen.end()) seen.push_back(m);
		}
	}
	Check(seen.size() == 15, "every state was reached");
}

} // namespace

int main() {
	TestStop();
	TestStarting();
	TestNames();
	TestSessionSaysTheSame();
	std::printf("NativeGpuUpscalerHelperPolicyTests: %d checks passed\n", g_checks);
	return 0;
}
