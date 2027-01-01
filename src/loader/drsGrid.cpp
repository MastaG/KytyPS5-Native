#include "loader/drsGrid.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "common/liveFlags.h"
#include "common/shippedFile.h"
#include "graphics/picture/control/imageOptionsCatalog.h"
#include "loader/drsGridFile.h"
#include "loader/loadedCode.h"
#include "loader/systemContent.h"

namespace Loader::DrsGrid {
namespace {
std::mutex        g_mutex;
Follower          g_follower; // under g_mutex
std::atomic<bool> g_follows {false};

void Say(const std::string& line) {
	if (!line.empty()) std::fprintf(stderr, "[drs-grid] %s\n", line.c_str());
}
double Now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
} // namespace

bool Setup(Program* program) {
	std::string id, version;
	if (!SystemContentParamSfoGetString("TITLE_ID", &id) || !SystemContentParamSfoGetString("APP_VER", &version)) return true;
	id              = Picture::Control::Catalog::CanonicalTitle(id.c_str()); // (another region's copy: the bytes decide)
	const auto path = Common::ShippedFile("title-profiles", "KYTY_TITLE_PROFILES_DIR", id + "-" + version + ".drs.json");
	if (path.empty()) return true;
	auto file = ReadPlace(path);
	if (file.place && (file.title_id != id || file.version != version)) file.place.reset(), file.problem = "it is for another executable than its name says";
	if (!file.place) {
		Say("the render size stays the engine's own: " + path.string() + " cannot be used: " + file.problem);
		return true;
	}
	const char* off    = std::getenv("KYTY_RENDER_DRS_GRID");
	const auto  result = Apply(file.place, off == nullptr || std::strcmp(off, "0") != 0, CodeOf(program));
	Say(result.line);
	const std::scoped_lock lock(g_mutex);
	g_follower = result.follower;
	g_follows.store(g_follower.Follows(), std::memory_order_relaxed);
	return result.outcome != Outcome::Failed;
}

void Follow(const Limits& limits) {
	static const Common::Live::Int wanted("KYTY_RENDER_DRS_GRID", 1);
	if (!Follows()) return;
	const std::scoped_lock lock(g_mutex);
	Say(g_follower.Follow(limits, wanted.Get() != 0, Now()));
}

bool Follows() { return g_follows.load(std::memory_order_relaxed); }

} // namespace Loader::DrsGrid
