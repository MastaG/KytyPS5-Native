#include "loader/taaJitterOrder.h"

#include <cstdio>
#include <mutex>

#include "graphics/picture/control/switches.h"
#include "graphics/picture/titles/profileReader.h"
#include "loader/loadedCode.h"
#include "loader/systemContent.h"

namespace Loader::TaaJitterOrder {
namespace {
std::mutex g_mutex;
Round      g_round; // under g_mutex

void Say(const std::string& line) {
	if (!line.empty()) std::fprintf(stderr, "[taa-jitter] %s\n", line.c_str());
}
} // namespace

bool Setup(Program* program, bool pssr_route) {
	namespace Control = Picture::Control;
	const auto file   = Control::ProfileOfThisProcess();
	if (file.empty()) return true;
	const auto profile = Picture::Titles::LoadProfile(file); // (what is wrong with it is said where the upscaler reads it)
	if (!profile.taa) return true;
	const Start start {.wanted = Control::TaaOfThisProcess().jitter_order, .pssr_route = pssr_route, .pro_mode = SystemContentIsTrinityMode()};
	const auto  result = Apply(profile.taa->jitter_order, start, CodeOf(program));
	Say(result.line);
	const std::scoped_lock lock(g_mutex);
	g_round = result.round;
	return result.outcome != Outcome::Failed;
}

uint32_t OwnRound() {
	const std::scoped_lock lock(g_mutex);
	return g_round.Own();
}
void SetRound(Steps steps, const std::string& why) {
	const std::scoped_lock lock(g_mutex);
	Say(g_round.Set(steps, why));
}

} // namespace Loader::TaaJitterOrder
