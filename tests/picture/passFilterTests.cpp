#include "graphics/picture/adapters/passFilter.h"

#include "picture/check.h"
#include "picture/shaders.h"

#include <cstring>

using namespace Picture::Adapters;
using namespace PictureTests;

namespace {
NativeUpscaler::Profiles::TitleProfile Profile() {
	NativeUpscaler::Profiles::TitleProfile p;
	p.taa_hash                = 1;
	p.taa_upsampling_hashes   = {2, 3};
	p.taa_composite_hash      = 4;
	p.taa_composite_hash_hdr  = 5;
	p.taa_hl_hash             = 4; // the last pass is the one before the UI, too
	p.taa_hl_hashes           = {6};
	p.taa_hl_hashes_hdr       = {5, 7};
	p.taa_hl_hashes_hdr_ui    = {8};
	p.taa_keep_taa_hashes     = {9, 6};
	p.taa_keep_taa_hashes_hdr = {10};
	p.taa_consumer_hashes     = {11};
	return p;
}
} // namespace

PICTURE_TEST(PassRolesOfAProfile) {
	const PassRoles roles(Profile(), 12);
	const Cut       want[] = {Cut::No,       Cut::Every, Cut::Every, Cut::Every, Cut::Every, Cut::Every, Cut::OnceEach,
	                          Cut::OnceEach, Cut::OnceA, Cut::OnceB, Cut::OnceB, Cut::Every, Cut::Every, Cut::No};
	for (uint64_t hash = 0; hash < std::size(want); hash++) CHECK(roles.Of(hash).cut == want[hash]);
	CHECK(std::strcmp(roles.Of(4).name, "taa_composite_hash") == 0 && std::strcmp(roles.Of(12).name, "pssr_scene_cs") == 0);
	CHECK(std::strcmp(roles.Of(6).name, "taa_hl_hashes") == 0 && std::strcmp(roles.Of(10).name, "keep_taa") == 0);
	CHECK(!roles.Empty() && PassRoles({}, 0).Empty() && !PassRoles({}, 12).Empty());
}

PICTURE_TEST(PassFilterAsksOnce) {
	const Shaders shaders({{0x1000, 1}, {0x2000, 99}, {0x3000, 0}});
	PassFilter    filter {PassRoles(Profile(), 0)};
	for (int i = 0; i < 3; i++) CHECK(filter.Of(0x1000) == Cut::Every && filter.Of(0x2000) == Cut::No && filter.Of(0) == Cut::No);
	CHECK(Shaders::Asked() == 2);
	// One that cannot be read is asked for again, and counts once it can.
	CHECK(filter.Of(0x3000) == Cut::No);
	Shaders::All()[0x3000] = 8;
	CHECK(filter.Of(0x3000) == Cut::OnceA);
	// Two that share a place in the thread's own table.
	Shaders::All()[0x1000 + 64 * 256] = 9;
	CHECK(filter.Of(0x1000 + 64 * 256) == Cut::OnceB && filter.Of(0x1000) == Cut::Every);
	PassFilter other {PassRoles({}, 0)};
	CHECK(other.Of(0x1000) == Cut::No);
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
