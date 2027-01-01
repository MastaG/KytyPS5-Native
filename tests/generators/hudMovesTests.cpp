// HUD elements that go with the scene (graphics/picture/framegen/hud), in both generators: for which pictures it takes over from the generator's own way to put the
// HUD on, and that all is as without it for the others. What it draws, the real shaders show in tests/HudMovesTests.cpp.
#include "generators/fsr3World.h"
#include "generators/makoWorld.h"
#include "graphics/picture/framegen/hud/rules.h"
#include "picture/check.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

using GeneratorTests::Fsr3World;
using GeneratorTests::MakoWorld;
namespace Fsr3 = Picture::FrameGen::Fsr3;
namespace Hud  = Picture::FrameGen::Hud;
namespace Mako = Picture::FrameGen::Mako;

namespace {
void CheckRules() {
	for (const auto& b: FakeVulkan::Broken()) std::fprintf(stderr, "%s\n", b.c_str());
	CHECK(FakeVulkan::Broken().empty());
}
// What the commands of one frame hold of it.
struct Commands {
	bool  looked = false, matched = false, put = false; // its elements found; held against the frame before's; put on
	bool  pasted = false;                               // makoHudPaste.comp
	bool  look_skips = false, put_skips = false;        // passes of it that the GPU runs only where there is something for them (KYTY_FRAMEGEN_HUD_SKIP)
	float t      = 0;
	friend bool operator==(const Commands&, const Commands&) = default;
};
Commands Taken() {
	Commands c;
	for (const auto& push: FakeVulkan::TakePushes()) {
		if (push.constants.size() == sizeof(Hud::Constants)) {
			Hud::Constants k;
			std::memcpy(&k, push.constants.data(), sizeof(k));
			if (k.strong <= 0 || k.strong > 0.01f) continue; // (makoFlow.comp's are as many bytes)
			c.looked  = c.looked || k.t == 0;
			const bool skips = push.x == 0;
			c.matched = c.matched || (k.t == 0 && (push.x == Hud::kElements || (skips && push.groups == 64))); // (of_elements in hudBuffer.glsl)
			(k.t == 0 ? c.look_skips : c.put_skips) |= skips;
			c.put     = c.put || k.t > 0;
			c.t       = std::max(c.t, k.t);
		} else if (push.constants.size() == 16) {
			int32_t size[2];
			std::memcpy(size, push.constants.data(), sizeof(size));
			c.pasted = c.pasted || (size[0] >= 1280 && size[1] >= 720); // (its size and two limits)
		}
	}
	return c;
}
constexpr Commands kNothing {};
Commands Put(float t, bool skips = false) { return {.looked = true, .matched = true, .put = true, .look_skips = skips, .put_skips = skips, .t = t}; }

template <class World>
constexpr bool kIsMako = std::is_same_v<World, MakoWorld>;

// A frame that is shown with a generated picture before it, whose HUD the generator put on itself; `looked`: this frame's elements were found all the same.
template <class World>
Commands AsBefore(bool looked) {
	return {.looked = looked, .pasted = kIsMako<World>};
}

template <class World>
void Pairs(World& w, bool dynamic) {
	const float t    = dynamic ? 0.3f : 0.5f;
	const auto  next = [&] {
        (void)FakeVulkan::TakePushes();
        const bool shown = dynamic ? w.Dynamic(0.3f) : w.Fixed();
        return std::pair {shown, Taken()};
	};
	const auto until = [&](const Commands& wanted) { // (it is made aside: some frames go by)
		for (int i = 0; i < 6; i++) {
			if (next().second == wanted) return true;
		}
		return false;
	};
	using Shown = std::pair<bool, Commands>;
	const Shown put {true, Put(t)};
	w.hud_moves = false;
	(void)next();
	CHECK(next() == Shown(true, AsBefore<World>(false)) && next() == Shown(true, AsBefore<World>(false)));
	w.hud_moves = true;
	CHECK(until(Put(t)) && next() == put && next() == put);

	// The history starts over: nothing to hold the next frame against.
	w.Pause();
	const auto first = next();
	CHECK(!first.first && !first.second.put && !first.second.matched);
	CHECK(until(Put(t)) && next() == put);

	// One frame without its picture without HUD: neither it nor the next one has a frame just before it that was looked at.
	w.hud_free = false;
	CHECK(next().second == (kIsMako<World> ? AsBefore<World>(false) : kNothing)); // (MAKO FG: the frame before's HUD, unmoved)
	w.hud_free = true;
	CHECK(next().second == AsBefore<World>(true) && next() == put);

	// ... without guides
	w.has_guides = false;
	CHECK(!next().second.put);
	w.has_guides = true;
	const auto after = next().second;
	CHECK(!after.put && !after.matched);
	CHECK(until(Put(t)) && next() == put);

	// ... in a format that is not taken
	const auto usual = w.format;
	w.format         = vk::Format::eR16G16B16A16Sfloat;
	w.Pause();
	CHECK(next().second == kNothing);
	w.format = usual;
	w.Pause();
	CHECK(!next().second.put && until(Put(t)));

	// Another size: made anew, and until it is there all is as before.
	w.size = {2560, 1440};
	if constexpr (!kIsMako<World>) w.hudless = w.size;
	w.Pause();
	CHECK(!next().second.put && until(Put(t)) && next() == put);

	// Turned off during play it is so with the next picture, and gives back what it had; on again it comes again.
	const uint64_t with = FakeVulkan::Bytes();
	w.hud_moves         = false;
	CHECK(next() == Shown(true, AsBefore<World>(false)));
	for (int i = 0; i < 4; i++) CHECK(next() == Shown(true, AsBefore<World>(false)));
	CHECK(with - FakeVulkan::Bytes() == Hud::BytesFor({2560, 1440}));
	w.hud_moves = true;
	CHECK(until(Put(t)) && next() == put && FakeVulkan::Bytes() == with);
	CheckRules();
}
} // namespace

PICTURE_TEST(HudMovesInMako) {
	for (const bool dynamic: {false, true}) {
		for (const auto format: {vk::Format::eA2B10G10R10UnormPack32, vk::Format::eR8G8B8A8Unorm}) {
			{
				MakoWorld w({}, true);
				w.format = format;
				Pairs(w, dynamic);
			}
			CHECK(FakeVulkan::Living() == 0);
		}
	}
}
PICTURE_TEST(HudMovesInFsr3) {
	for (const bool dynamic: {false, true}) {
		for (const auto format: {vk::Format::eA2B10G10R10UnormPack32, vk::Format::eR8G8B8A8Unorm}) {
			for (const uint32_t working_height: {0u, 1080u}) {
				{
					Fsr3::Settings settings;
					settings.working_height = working_height;
					Fsr3World w(settings);
					w.format = format;
					if (working_height == 0) {
						Pairs(w, dynamic);
					} else { // (its pictures are made, and the HUD put on, at that height)
						w.hud_moves = true;
						for (int i = 0; i < 4; i++) (void)(dynamic ? w.Dynamic(0.3f) : w.Fixed());
						(void)FakeVulkan::TakePushes();
						CHECK((dynamic ? w.Dynamic(0.3f) : w.Fixed()) && Taken() == Put(dynamic ? 0.3f : 0.5f));
						CheckRules();
					}
				}
				CHECK(FakeVulkan::Living() == 0);
			}
		}
	}
}

// KYTY_FRAMEGEN_HUD_SKIP, turned on and off during play: from the next frame on, with no picture left out and no memory of its own.
template <class World>
void SkipsFromTheNextFrame(World& w, bool dynamic) {
	const float t    = dynamic ? 0.3f : 0.5f;
	const auto  next = [&] {
        (void)FakeVulkan::TakePushes();
        return (dynamic ? w.Dynamic(0.3f) : w.Fixed()) ? Taken() : kNothing;
	};
	w.hud_moves = true;
	for (int i = 0; i < 6; i++) (void)next();
	CHECK(next() == Put(t));
	const uint64_t bytes = FakeVulkan::Bytes();
	for (const bool skip: {true, false, true}) {
		w.hud_skip = skip;
		CHECK(next() == Put(t, skip) && next() == Put(t, skip) && FakeVulkan::Bytes() == bytes);
	}
	w.hud_moves = false; // (alone it does nothing)
	CHECK(next() == AsBefore<World>(false));
	w.hud_moves = true;
	for (int i = 0; i < 6; i++) (void)next();
	CHECK(next() == Put(t, true));
	CheckRules();
}
PICTURE_TEST(HudSkipFromTheNextFrame) {
	for (const bool dynamic: {false, true}) {
		{
			MakoWorld w({}, true);
			SkipsFromTheNextFrame(w, dynamic);
		}
		{
			Fsr3World w;
			SkipsFromTheNextFrame(w, dynamic);
		}
		CHECK(FakeVulkan::Living() == 0);
	}
}

// Where there is nothing for it to do, nothing is made of it.
PICTURE_TEST(HudMovesHasNothingToDo) {
	const auto none = [](auto& w) {
		w.hud_moves = true;
		for (int i = 0; i < 4; i++) (void)w.Fixed();
		const auto c = Taken();
		CHECK(!c.looked && !c.put);
		CheckRules();
	};
	{
		MakoWorld w; // a title without pictures without HUD
		none(w);
	}
	{
		Mako::RuntimeSettings settings; // KYTY_MAKO_FG_HUD_MASK=0
		settings.hud.on = false;
		MakoWorld w(settings, true);
		none(w);
	}
	{
		Fsr3World w;
		w.title_hudless = w.hud_free = false;
		none(w);
	}
}

// A held-out sample keeps a frame from MAKO FG: the flow spans two, and an element would seem to go twice its way.
PICTURE_TEST(HudMovesNotOverAHeldOutFrame) {
	Mako::RuntimeSettings settings;
	settings.dump = {.dir = MakoWorld::Folder(), .at = {0.0}, .frames = 1, .holdout = true};
	MakoWorld w(settings, true);
	w.size      = {1280, 720};
	w.hud_moves = true;
	std::vector<Commands> seen;
	for (int i = 0; i < 8; i++) {
		(void)FakeVulkan::TakePushes();
		(void)w.Fixed();
		seen.push_back(Taken());
	}
	CHECK(!seen[1].looked && !seen[2].looked && !seen[2].put && !seen[3].put && seen[7] == Put(0.5f));
	CheckRules();
}

// Whatever of it cannot be made: pictures are generated as without it, nothing of it is left, and turned off and on it is tried again.
PICTURE_TEST(HudMovesThatCannotBeMade) {
	const auto each = [](const auto& make) {
		int failed = 0;
		for (long at = 1; at < 40; at++) {
			{
				auto w = make();
				for (int i = 0; i < 4; i++) (void)w->Fixed();
				const uint64_t before = FakeVulkan::Bytes();
				const int      living = FakeVulkan::Living();
				FakeVulkan::FailAt(at);
				w->hud_moves = true;
				for (int i = 0; i < 2; i++) CHECK(w->Fixed());
				(void)FakeVulkan::TakePushes();
				CHECK(w->Fixed());
				const bool puts = Taken().put;
				if (!puts) {
					failed++;
					for (int i = 0; i < 4; i++) CHECK(w->Fixed());
					CHECK(FakeVulkan::Bytes() == before && FakeVulkan::Living() <= living + 4); // (views until the GPU is through them)
				}
				FakeVulkan::FailAt(1'000'000); // (nothing fails from here on)
				w->hud_moves = false;
				CHECK(w->Fixed() && w->Fixed() && w->Fixed());
				w->hud_moves = true;
				for (int i = 0; i < 4; i++) CHECK(w->Fixed());
				(void)FakeVulkan::TakePushes();
				CHECK(w->Fixed() && Taken().put);
			}
			CHECK(FakeVulkan::Living() == 0);
			CheckRules();
		}
		CHECK(failed > 10);
	};
	Mako::RuntimeSettings settings;
	settings.optical_flow = false; // (FidelityFX does not check the views it makes at each dispatch)
	each([&] { return std::make_unique<MakoWorld>(settings, true); });
}
