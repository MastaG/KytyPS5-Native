#include "graphics/picture/adapters/passFilter.h"

#include "picture/check.h"
#include "picture/shaders.h"

#include <cstring>
#include <optional>

using namespace Picture::Adapters;
using namespace PictureTests;

namespace {
struct Row { // what is expected of a shader
	uint64_t    hash;
	Cut         cut;
	const char* name;
};
// Every entry of a profile that names a pass, each with shaders of its own.
constexpr Row kRows[] = {{1, Cut::Every, "taa_hash"},
                         {2, Cut::Every, "taa_upsampling_hashes"},
                         {3, Cut::Every, "taa_upsampling_hashes"},
                         {4, Cut::Every, "taa_consumer_hash"},
                         {5, Cut::Every, "taa_out_consumer_hash"},
                         {6, Cut::Every, "taa_composite_hash"},
                         {7, Cut::Every, "taa_composite_hash_hdr"},
                         {8, Cut::Every, "taa_consumer_hashes"},
                         {9, Cut::OnceEach, "taa_hl_hash"},
                         {10, Cut::OnceEach, "taa_hl_hashes"},
                         {11, Cut::OnceEach, "taa_hl_hashes_hdr"},
                         {12, Cut::OnceA, "taa_hl_hashes_hdr_ui"},
                         {13, Cut::OnceB, "keep_taa"},
                         {14, Cut::OnceB, "keep_taa"},
                         {15, Cut::Every, "pssr_scene_cs"}};
constexpr uint64_t kScenePass = 15;

NativeUpscaler::Profiles::TitleProfile Profile() {
	NativeUpscaler::Profiles::TitleProfile p;
	p.taa_hash                = 1;
	p.taa_upsampling_hashes   = {2, 3};
	p.taa_consumer_hash       = 4;
	p.taa_out_consumer_hash   = 5;
	p.taa_composite_hash      = 6;
	p.taa_composite_hash_hdr  = 7;
	p.taa_consumer_hashes     = {8};
	p.taa_hl_hash             = 9;
	p.taa_hl_hashes           = {10};
	p.taa_hl_hashes_hdr       = {11};
	p.taa_hl_hashes_hdr_ui    = {12};
	p.taa_keep_taa_hashes     = {13};
	p.taa_keep_taa_hashes_hdr = {14};
	return p;
}
} // namespace

PICTURE_TEST(PassRolesOfAProfile) {
	const PassRoles roles(Profile(), kScenePass);
	for (const Row& row: kRows) {
		const auto role = roles.Of(row.hash);
		CHECK(role.hash == row.hash && role.cut == row.cut && std::strcmp(role.name, row.name) == 0);
	}
	CHECK(roles.Of(0).cut == Cut::No && roles.Of(16).cut == Cut::No && PassRoles(Profile(), 0).Of(kScenePass).cut == Cut::No);
	CHECK(!roles.Empty() && PassRoles({}, 0).Empty() && !PassRoles({}, kScenePass).Empty());
}

PICTURE_TEST(PassRolesOfAShaderNamedTwice) { // what needs every pass goes before what needs the first one of a frame
	NativeUpscaler::Profiles::TitleProfile p;
	p.taa_composite_hash  = 1; // the last pass is the one before the UI, too
	p.taa_hl_hash         = 1;
	p.taa_hl_hashes       = {2};
	p.taa_keep_taa_hashes = {2};
	const PassRoles roles(p, 0);
	CHECK(roles.Of(1).cut == Cut::Every && std::strcmp(roles.Of(1).name, "taa_composite_hash") == 0);
	CHECK(roles.Of(2).cut == Cut::OnceEach && std::strcmp(roles.Of(2).name, "taa_hl_hashes") == 0);
}

PICTURE_TEST(PassFilterAsksOnce) {
	const Shaders shaders({{0x1000, 1}, {0x2000, 99}, {0x3000, 0}, {0x5100, 13}});
	PassFilter    filter {PassRoles(Profile(), 0)};
	for (int i = 0; i < 3; i++) CHECK(filter.Of(0x1000) == Cut::Every && filter.Of(0x2000) == Cut::No && filter.Of(0) == Cut::No);
	CHECK(Shaders::Asked() == 2);
	CHECK(filter.Of(0x3000) == Cut::No); // a copy of one that could not be read
	CHECK(filter.Of(0x5100) == Cut::OnceB && filter.Of(0x1000) == Cut::Every); // (they share a place in a thread's own table)
	PassFilter other {PassRoles({}, 0)};
	CHECK(other.Of(0x1000) == Cut::No && filter.Of(0x1000) == Cut::Every);
}

PICTURE_TEST(PassFilterRebuilt) { // where the last one was: nothing of it is left
	const Shaders             shaders({{0x1000, 1}});
	std::optional<PassFilter> filter;
	filter.emplace(PassRoles(Profile(), 0));
	CHECK(filter->Of(0x1000) == Cut::Every);
	filter.emplace(PassRoles({}, 0));
	CHECK(filter->Of(0x1000) == Cut::No);
}

PICTURE_TEST(PassFilterAsksAgainForOneItCannotRead) {
	const Shaders shaders({});
	PassFilter    filter {PassRoles(Profile(), 0)};
	const auto    unmapped = 0x700000000000ull;
	CHECK(filter.Of(unmapped) == Cut::No);
	Shaders::All()[unmapped] = 12;
	CHECK(filter.Of(unmapped) == Cut::OnceA);
}

PICTURE_TEST(PassFilterForgetsWhenFull) {
	std::map<uint64_t, uint64_t> many;
	for (uint64_t i = 1; i <= 4097; i++) many[i << 8u] = i == 1 ? 1 : 1000 + i;
	const Shaders shaders(many);
	PassFilter    filter {PassRoles(Profile(), 0)};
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
