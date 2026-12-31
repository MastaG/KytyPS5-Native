#include "graphics/picture/adapters/passFilter.h"

#include "picture/check.h"
#include "picture/shaders.h"

#include <cstring>
#include <optional>

using namespace Picture;
using namespace Picture::Adapters;
using namespace PictureTests;

namespace {
struct Row { // what is expected of a shader
	uint64_t    hash;
	Cut         cut;
	const char* name;
};
// Every entry of a profile that names a pass, each with shaders of its own.
constexpr Row kRows[] = {{1, Cut::Every, "taa"},
                         {2, Cut::Every, "taa, upscaling"},
                         {3, Cut::Every, "taa, upscaling"},
                         {4, Cut::Every, "taa, reader"},
                         {5, Cut::Every, "taa, converter"},
                         {6, Cut::Every, "last pass"},
                         {7, Cut::Every, "last pass, HDR"},
                         {8, Cut::Every, "taa, reader"},
                         {9, Cut::OnceEach, "without hud"},
                         {10, Cut::OnceEach, "without hud, other size"},
                         {11, Cut::OnceEach, "without hud, HDR"},
                         {12, Cut::OnceA, "hud pass, HDR"},
                         {13, Cut::OnceB, "keep_taa"},
                         {14, Cut::OnceB, "keep_taa"},
                         {15, Cut::Every, "pssr scene"},
                         {16, Cut::Every, "effects"}};
constexpr uint64_t kScenePass = 15;

Facts::TitleProfile Profile() {
	Facts::TitleProfile p;
	auto&               taa       = p.taa.emplace();
	taa.shader            = 1;
	taa.upscaling_shaders = {2, 3};
	taa.readers           = {4, 8};
	taa.converter.emplace().shader = 5;
	auto& pass        = p.last_pass.emplace();
	pass.sdr.shader   = 6;
	pass.hdr.emplace().shader = 7;
	pass.effects.shader = 16;
	pass.keep_taa     = {13};
	pass.keep_taa_hdr = {14};
	auto& hud            = p.framegen.without_hud.emplace();
	hud.composite        = 9;
	hud.other_composites = {10};
	hud.hdr_composites   = {11};
	hud.hdr_hud_passes   = {12};
	p.pssr.scene_pass.shader_hash = kScenePass;
	return p;
}
} // namespace

PICTURE_TEST(PassRolesOfAProfile) {
	const PassRoles roles(Profile());
	for (const Row& row: kRows) {
		const auto role = roles.Of(row.hash);
		CHECK(role.hash == row.hash && role.cut == row.cut && std::strcmp(role.name, row.name) == 0);
	}
	CHECK(roles.Of(0).cut == Cut::No && roles.Of(17).cut == Cut::No);
	CHECK(!roles.Empty() && PassRoles(Facts::TitleProfile {}).Empty());
}

PICTURE_TEST(PassRolesOfTheToneTable) { // (whether it is taken out goes with the player's choice: Frames::HookOf)
	Facts::TitleProfile p;
	p.tone.emplace().shader = 1;
	CHECK(PassRoles(p).Of(1).cut == Cut::ForTone);
}

PICTURE_TEST(PassRolesOfAShaderNamedTwice) { // what needs every pass goes before what needs the first one of a frame
	Facts::TitleProfile p;
	auto&               pass = p.last_pass.emplace();
	auto&               hud  = p.framegen.without_hud.emplace();
	pass.sdr.shader          = 1; // the last pass is the one before the UI, too
	hud.composite            = 1;
	hud.other_composites     = {2};
	pass.keep_taa            = {2};
	const PassRoles roles(p);
	CHECK(roles.Of(1).cut == Cut::Every && std::strcmp(roles.Of(1).name, "last pass") == 0);
	CHECK(roles.Of(2).cut == Cut::OnceEach && std::strcmp(roles.Of(2).name, "without hud, other size") == 0);
}

PICTURE_TEST(PassFilterAsksOnce) {
	const Shaders shaders({{0x1000, 1}, {0x2000, 99}, {0x3000, 0}, {0x5100, 13}});
	PassFilter    filter {PassRoles(Profile())};
	for (int i = 0; i < 3; i++) CHECK(filter.Of(0x1000) == Cut::Every && filter.Of(0x2000) == Cut::No && filter.Of(0) == Cut::No);
	CHECK(Shaders::Asked() == 2);
	CHECK(filter.Of(0x3000) == Cut::No); // a copy of one that could not be read
	CHECK(filter.Of(0x5100) == Cut::OnceB && filter.Of(0x1000) == Cut::Every); // (they share a place in a thread's own table)
	PassFilter other {PassRoles(Facts::TitleProfile {})};
	CHECK(other.Of(0x1000) == Cut::No && filter.Of(0x1000) == Cut::Every);
}

PICTURE_TEST(PassFilterRebuilt) { // where the last one was: nothing of it is left
	const Shaders             shaders({{0x1000, 1}});
	std::optional<PassFilter> filter;
	filter.emplace(PassRoles(Profile()));
	CHECK(filter->Of(0x1000) == Cut::Every);
	filter.emplace(PassRoles(Facts::TitleProfile {}));
	CHECK(filter->Of(0x1000) == Cut::No);
}

PICTURE_TEST(PassFilterAsksAgainForOneItCannotRead) {
	const Shaders shaders({});
	PassFilter    filter {PassRoles(Profile())};
	const auto    unmapped = 0x700000000000ull;
	CHECK(filter.Of(unmapped) == Cut::No);
	Shaders::All()[unmapped] = 12;
	CHECK(filter.Of(unmapped) == Cut::OnceA);
}

PICTURE_TEST(PassFilterForgetsWhenFull) {
	std::map<uint64_t, uint64_t> many;
	for (uint64_t i = 1; i <= 4097; i++) many[i << 8u] = i == 1 ? 1 : 1000 + i;
	const Shaders shaders(many);
	PassFilter    filter {PassRoles(Profile())};
	for (const auto& [at, hash]: many) filter.Of(at);
	CHECK(Shaders::Asked() == 4097);
	CHECK(filter.Of(0x100) == Cut::Every && Shaders::Asked() == 4098);
	CHECK(filter.Of(0x100) == Cut::Every && Shaders::Asked() == 4098);
}

PICTURE_TEST(PassFilterDepthWrite) {
	uint32_t ctx[0x400] {};
	ctx[0x007] = 3839u | (2159u << 16u);
	ctx[0x010] = 3;
	ctx[0x014] = 0x12345678;
	ctx[0x01C] = 0xffffff01;
	ctx[0x200] = 6;
	auto t     = DepthWriteOf(ctx);
	CHECK(t.base == 0x11234567800ull && t.w == 3840 && t.h == 2160 && t.z_info == 3);
	ctx[0x200] = 2; // tested, not written
	CHECK(DepthWriteOf(ctx).base == 0);
	ctx[0x200] = 6;
	ctx[0x010] = 0x100; // no format
	CHECK(DepthWriteOf(ctx).base == 0);
}
