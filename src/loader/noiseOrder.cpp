#include "loader/noiseOrder.h"

#include <cstdio>
#include <mutex>

#include "common/liveFlags.h"
#include "graphics/picture/control/switches.h"
#include "graphics/picture/titles/profileReader.h"
#include "loader/fadePattern.h"
#include "loader/loadedCode.h"

namespace Loader::NoiseOrder {
namespace {
std::mutex g_mutex;
Follower   g_follower; // under g_mutex

void Say(const std::string& line) {
	if (!line.empty()) std::fprintf(stderr, "[noise-order] %s\n", line.c_str());
}
} // namespace

bool Setup(Program* program) {
	namespace Control = Picture::Control;
	const auto file   = Control::ProfileOfThisProcess();
	if (file.empty()) return true;
	const auto profile = Picture::Titles::LoadProfile(file); // (what is wrong with it is said where the upscaler reads it)
	if (!profile.taa) return true;
	const auto code   = CodeOf(program);
	const auto result = Apply(profile.taa->noise_step, Control::TaaOfThisProcess().noise_order, FadePattern::EndOfRoom(code), code);
	Say(result.line);
	const std::scoped_lock lock(g_mutex);
	g_follower = result.follower;
	return result.outcome != Outcome::Failed;
}

void Follow(bool upscaler) {
	static const Common::Live::Int wanted("KYTY_NOISE_ORDER", kOwn);
	const std::scoped_lock         lock(g_mutex);
	Say(g_follower.Follow(upscaler, static_cast<uint32_t>(wanted.Get())));
}

} // namespace Loader::NoiseOrder
