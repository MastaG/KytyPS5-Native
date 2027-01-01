#include "graphics/picture/upscale/fsr31/server.h"

#include <memory>
#include <utility>

#include "graphics/picture/base/base.h"
#include "graphics/picture/upscale/fsr31/connection.h"
#include "graphics/picture/upscale/fsr31/context.h"
#include "graphics/picture/upscale/fsr31/device.h"
#include "graphics/picture/upscale/fsr31/frameRules.h"
#include "graphics/picture/upscale/fsr31/frameTimes.h"
#include "graphics/picture/upscale/fsr31/gpuJob.h"
#include "graphics/picture/upscale/fsr31/images.h"

namespace Picture::Upscale::Fsr31 {
namespace {

// Why there is no picture; the numbers stand in the log.
enum class Fault : int { None = 0, Size = 1, Context = 2, Record = 3, Submit = 4, Wait = 5 };

class Server {
public:
	Server(OwnedFd socket, const Settings& settings): kyty_(std::move(socket)), settings_(settings) {}
	~Server() = default; // GpuDone first. The members go, the last one first: the socket closes once all memory is back
	Server(const Server&)            = delete;
	Server& operator=(const Server&) = delete;

	void Run();
	bool GpuDone() { return job_.Done(kLastWaitNs); }
	void HangUp() { kyty_ = Connection(OwnedFd()); }

private:
	// With GpuJob::kWaitNs less than the 5 s that a stop waits for this server's end (session.cpp).
	static constexpr uint64_t kLastWaitNs = 4'000'000'000;

	// Of what has just failed.
	[[nodiscard]] Wire::Status Why() const { return shortage_.Seen() ? Wire::kStatusNoRoom : Wire::kStatusFailed; }

	bool  LayOut();
	Fault Render(const Wire::WireFrame& f, Wire::WireDone* done);

	Connection       kyty_;
	const Settings&  settings_;
	Wire::WireLayout layout_ {};
	FrameTimes       times_;
	Shortage         shortage_;
	Device           device_ {shortage_};
	Images           images_ {device_};
	GpuJob           job_ {device_};
	Context          context_ {device_, images_, settings_.half_precision};
};

// Makes the images Kyty asks for and all that a frame needs but FidelityFX's context, and sends the images. A layout it cannot serve is refused.
// False: that was all.
bool Server::LayOut() {
	const auto layout = kyty_.TakeLayout();
	if (!layout) return false;
	layout_ = *layout;
	ImageFiles  files; // (Kyty holds its own once they are sent)
	const bool  made = device_.Make(settings_.graphics_queue) && images_.MakeShared(layout_, &files) && job_.Make();
	const bool  ok   = kyty_.AnswerLayout(made ? Wire::kStatusOk : Why(), files) && made;
	const auto& r    = layout_.r;
	LogJson("{\"event\":\"fsr3_layout\",\"ok\":%d,\"flags\":\"0x%x\",\"color\":[%u,%u,%u],\"depth\":[%u,%u,%u],\"motion\":[%u,%u,%u],"
	        "\"output\":[%u,%u,%u]}",
	        ok ? 1 : 0, layout_.flags, r[Wire::kColor].w, r[Wire::kColor].h, r[Wire::kColor].format, r[Wire::kDepth].w, r[Wire::kDepth].h,
	        r[Wire::kDepth].format, r[Wire::kMotion].w, r[Wire::kMotion].h, r[Wire::kMotion].format, r[Wire::kOutput].w, r[Wire::kOutput].h,
	        r[Wire::kOutput].format);
	return ok;
}

// One frame: FSR 3.1 over the images the game's copies have filled, waited for.
Fault Server::Render(const Wire::WireFrame& f, Wire::WireDone* done) {
	if (!Fits(f, layout_)) return Fault::Size;
	if (!context_.Made() && !context_.Make(layout_)) return Fault::Context;
	const double          began   = MonoSec();
	const VkCommandBuffer command = job_.Begin();
	if (command == VK_NULL_HANDLE) return Fault::Record;
	images_.EnterGeneral(command);
	job_.StartClock();
	const bool recorded = context_.Record(command, f);
	job_.StopClock();
	if (!job_.End() || !recorded) return Fault::Record;
	if (!job_.Submit()) return Fault::Submit;
	if (!job_.Wait(f.id, [this] { return !kyty_.Closed(); })) return Fault::Wait;
	done->gpu_ms_total = done->gpu_ms_hlx = job_.GpuMs();
	done->cpu_ms                          = static_cast<float>((MonoSec() - began) * 1e3);
	times_.Add(f, done->gpu_ms_hlx, done->cpu_ms);
	return Fault::None;
}

void Server::Run() {
	if (!LayOut()) return;
	if (!settings_.timing_csv.empty()) times_.WriteTo(settings_.timing_csv);
	while (const auto frame = kyty_.TakeFrame()) {
		Wire::WireDone done {Wire::kDoneMagic, 0, frame->id, 0, 0, 0, 0};
		const Fault    fault = Render(*frame, &done);
		if (fault != Fault::None) {
			done.status = Why(); // Kyty keeps the game's own picture for this frame, and stops this upscaler
			LogJson("{\"event\":\"fsr3_frame_failed\",\"invocation\":%llu,\"why\":%d,\"no_room\":%d}", static_cast<unsigned long long>(frame->id),
			        static_cast<int>(fault), shortage_.Seen() ? 1 : 0);
		}
		if (!kyty_.Answer(done) || fault != Fault::None) return;
	}
}

} // namespace

void Serve(OwnedFd socket, const Settings& settings) {
	auto server = std::make_unique<Server>(std::move(socket), settings);
	server->Run();
	if (server->GpuDone()) return;
	LogJson("{\"event\":\"fsr3_error\",\"what\":\"the GPU is not done with the last frame: its memory stays\"}");
	server.release()->HangUp(); // (freed under a GPU that goes on after all, it would be a page fault)
}

} // namespace Picture::Upscale::Fsr31
