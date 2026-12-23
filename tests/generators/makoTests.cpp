// Kyty's runtime for MAKO FG with FidelityFX's optical flow, over a device that keeps books (fakeVulkan.h).
#include "generators/makoWorld.h"
#include "picture/check.h"

#include <cstdio>

using GeneratorTests::MakoWorld;
namespace Mako = Picture::FrameGen::Mako;

namespace {
void CheckRules() {
	for (const auto& b: FakeVulkan::Broken()) std::fprintf(stderr, "%s\n", b.c_str());
	CHECK(FakeVulkan::Broken().empty());
}
} // namespace

PICTURE_TEST(MakoRuns) {
	for (const bool dynamic: {false, true}) {
		for (const auto format: {vk::Format::eA2B10G10R10UnormPack32, vk::Format::eR8G8B8A8Unorm}) {
			{
				MakoWorld w;
				w.format        = format;
				const auto next = [&] { return dynamic ? w.Dynamic(0.3f) : w.Fixed(); };
				CHECK(!next() && next() && next() && next());
				w.Pause();
				CHECK(!next() && next());
				w.size = {2560, 1440};
				CHECK(!next() && next() && !w.Get().Failed());
			}
			CheckRules();
			CHECK(FakeVulkan::Living() == 0);
		}
	}
}
