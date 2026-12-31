// A session whose upscaler is a FakeServer. No program is started: it stands for the FSR 3.1 server in this process, or, with
// HelperPaths::external_socket, for a helper somebody else has started.
#pragma once
#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/session.h"
#include "picture/fakeKfd.h"
#include "picture/fakeServer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <sys/un.h>

namespace PictureTests {
using namespace Picture::Upscale;

template <class Done>
bool Soon(Done done) { // (what another thread does)
	for (int i = 0; i < 5000 && !done(); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
	return done();
}

// What happens round the session, in its order: "map 1", "images gone", "join", log lines by their event.
struct Notes {
	std::vector<std::string> all;
	static Notes&            The() {
        static Notes one;
        return one;
	}
	static void        Add(std::string what) { The().all.push_back(std::move(what)); }
	[[nodiscard]] long Count(const std::string& what) const { return std::count(all.begin(), all.end(), what); }
	std::string        Take() { // all of them since the last time
        std::string s;
        for (const auto& n: std::exchange(all, {})) s += (s.empty() ? "" : ", ") + n;
        return s;
	}
};
inline std::function<Kind()> Always(Kind kind) { // a choice that does not change
	return [kind] { return kind; };
}
inline std::atomic<double> g_now {1000}; // the time, which stands still (a session's threads read it too)
inline int              g_measured = 0; // ends whose memory was measured
inline int              g_short    = 0; // of these, those for lack of memory
inline std::string      g_last_line;  // of the log
inline std::map<std::string, std::string> g_line_of; // the last one of each event
inline Picture::OwnedFd g_kytys_end;  // what the next start gets for a socket

inline std::string SocketPath() {
	return "/tmp/kyty-picture-tests-" + std::to_string(getpid()) + ".sock";
}
// A server's own socket at `path`.
inline OwnedFd Listen(const std::string& path) {
	OwnedFd     s(socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0));
	sockaddr_un at {};
	at.sun_family = AF_UNIX;
	std::strncpy(at.sun_path, path.c_str(), sizeof(at.sun_path) - 1);
	unlink(path.c_str());
	CHECK(bind(s.Get(), reinterpret_cast<sockaddr*>(&at), sizeof(at)) == 0 && listen(s.Get(), 1) == 0);
	return s;
}

// What a frame came to that its server has refused, or was late with. `stood_still_ms`: of the 500 that it was waited for.
inline FrameAnswer Refused() {
	return {.end = FrameEnd::Refused, .status = Wire::kStatusFailed, .waited_ms = 10};
}
inline FrameAnswer Late(const Common::Standstill& stood_still = {}) {
	return {.end = FrameEnd::Timeout, .waited_ms = 500, .limit_ms = 500, .stood_still = stood_still};
}
// Somebody has looked, and found the system short of memory: the first look, with nothing known of a stall.
inline void FindsMemoryShort(Session& s) {
	s.NoteMemory({.available = 36});
}

class FakeSession {
public:
	explicit FakeSession(HelperPaths with = {}, const Pipelining& pipelining = {}, bool defer_free = false, bool patient = true)
	    : paths(std::move(with)), tier(paths), images(page,
	                                                  {[](int, uint64_t va, uint64_t, uint32_t format, uint32_t w, uint32_t h) -> std::optional<Picture::Gpu::Imported> {
		                                                   if (std::exchange(RefusesImages(), false)) return std::nullopt;
		                                                   return Picture::Gpu::Imported {1, Picture::Gpu::LinearTexture(va, w, h, format)};
	                                                   },
	                                                   [](std::span<const uint64_t> handles) { Notes::Add("unmap " + std::to_string(handles.size())); }},
	                                                  defer_free),
	      session({.paths       = paths,
	               .tier        = tier,
	               .images      = images,
	               .fsr31_start = [] { const int end = dup(g_kytys_end.Get()); g_kytys_end.Reset(); return end; },
	               .fsr31_join  = [](double) { Notes::Add("join"); return true; },
	               .network_new = [] { Notes::Add("network new"); },
	               .images_gone = [] { Notes::Add("images gone"); },
	               .memory_back = [](long, bool short_of_memory) { g_measured++, g_short += short_of_memory ? 1 : 0; },
	               .wake_worker = [] { Notes::Add("wake"); },
	               .patient     = patient},
	              pipelining) {
		FakeKfd::Install();
		CHECK(page.Open({}));
		g_now = 1000;
		Notes::The().all.clear();
		Picture::MonoSetSource([] { return g_now.load(); });
		Picture::LogSetSink([](const char* line) {
			g_last_line = line;
			const std::string s(line), key = "\"event\":\"";
			const size_t      at = s.find(key) + key.size();
			const std::string event = s.substr(at, s.find('"', at) - at);
			g_line_of[event]          = s;
			Notes::Add(event);
		});
	}
	~FakeSession() {
		Picture::MonoSetSource(nullptr);
		Picture::LogSetSink(nullptr);
	}
	static bool& RefusesImages() { // the next one
		static bool refuses = false;
		return refuses;
	}

	// A start whose server answers `reply`, and the trial with `trial_status`. True: it runs then, and `layout` and `trial` are what the server was told.
	// `network` is the external helper's.
	bool Start(const Wire::WireLayoutReply& reply = FakeServer::Accepts(), Kind kind = Kind::Hlx) {
		if (paths.external_socket) {
			const OwnedFd listens = Listen(*paths.external_socket);
			CHECK(session.Start(Always(kind), [this] { return Connect(); }));
			server.emplace(OwnedFd(accept(listens.Get(), nullptr, nullptr)));
			unlink(paths.external_socket->c_str());
		} else {
			server.emplace();
			g_kytys_end = std::move(server->kyty);
			CHECK(session.Start(Always(Kind::Fsr3), [this] { return Connect(); }));
		}
		const bool tries = reply.status == 0 && !RefusesImages(); // (else the connection may be closed by now)
		server->Reply(reply);
		if (tries && trial_note) server->Note(0, *trial_note);
		if (tries) server->Done(0, trial_status);
		CHECK(Soon([this] { return session.Now().phase != Phase::Starting; }));
		if (session.Running()) {
			layout = server->Take<Wire::WireLayout>();
			trial  = server->Take<Wire::WireFrame>();
		}
		return session.Running();
	}
	bool Connect() {
		const auto mapped = session.Connect({.layout = SomeLayout(), .create_flags = [] { return 0x49u; }, .pipelining = pipelining, .trial = {.render = {1280, 720}, .output = {2560, 1440}, .reset = 1}, .trial_ms = trial_ms});
		return mapped.has_value();
	}

	HelperPaths                    paths;
	TierNote                       tier;
	Picture::Gpu::ControlPage      page;
	SharedImages                   images;
	Session                        session;
	std::optional<FakeServer>      server;
	Wire::WireLayout               layout {};
	Wire::WireFrame                trial {};
	int32_t                        trial_status = 0;
	std::optional<int32_t>         trial_note; // a server that knows Pipelining
	bool                           pipelining = true; // of the next start's plan
	int                            trial_ms   = HelperLink::kTrialMs;
};

} // namespace PictureTests
