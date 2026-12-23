// The FSR 3 generator with FidelityFX's own code, over a device that keeps books (fakeVulkan.h).
#include "generators/fsr3World.h"
#include "picture/check.h"

#include <cstdio>

using GeneratorTests::Fsr3World;
namespace Fsr3 = Picture::FrameGen::Fsr3;

namespace {
void CheckRules() {
	for (const auto& b: FakeVulkan::Broken()) std::fprintf(stderr, "%s\n", b.c_str());
	CHECK(FakeVulkan::Broken().empty());
}
} // namespace

// The usual way, at both cadences: the first frame fills the history, each later one gives a picture, and nothing is left behind.
PICTURE_TEST(Fsr3Runs) {
	for (const bool dynamic: {false, true}) {
		for (const auto format: {vk::Format::eA2B10G10R10UnormPack32, vk::Format::eR8G8B8A8Unorm, vk::Format::eB8G8R8A8Unorm}) {
			for (const uint32_t lines: {0u, 1080u}) {
				Fsr3::Settings settings;
				settings.working_height = lines;
				{
					Fsr3World w(settings);
					w.format        = format;
					const auto next = [&] { return dynamic ? w.Dynamic() : w.Fixed(); };
					CHECK(!next() && next() && next() && next());
					w.Pause();
					CHECK(!next() && next());
					w.size = {2560, 1440};
					w.Pause();
					CHECK(!next() && next() && !w.off);
				}
				CheckRules();
				CHECK(FakeVulkan::Living() == 0);
			}
		}
	}
}
