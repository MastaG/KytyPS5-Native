#include "graphics/presentation/sdrScreen.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace Libs::Graphics::SdrScreen {

static const char* FileToMake() {
	const char* on = std::getenv("KYTY_SDR_OUTPUT");
	if (on != nullptr && on[0] == '0') return nullptr;
	const char* file = std::getenv("KYTY_SDR_OUTPUT_FILE");
	return file != nullptr && file[0] != '\0' ? file : nullptr;
}

void TitleShown(double at, bool hdr) noexcept {
	static const char* const file = FileToMake();
	static std::atomic_bool  over {file == nullptr};
	if (over.load(std::memory_order_relaxed)) return;
	static std::mutex mutex;
	static Watch      watch;
	std::scoped_lock  lock(mutex);
	const bool        ask = watch.Shown(at, hdr);
	if (watch.Over()) over.store(true, std::memory_order_relaxed);
	if (!ask) return;
	if (std::FILE* f = std::fopen(file, "we"); f != nullptr) {
		std::fclose(f);
		std::fprintf(stderr, "video out: the title shows SDR, the screen may leave HDR for it (KYTY_SDR_OUTPUT)\n");
	} else {
		std::fprintf(stderr, "video out: the title shows SDR, but %s cannot be made: the screen stays in HDR\n", file);
	}
}

} // namespace Libs::Graphics::SdrScreen
