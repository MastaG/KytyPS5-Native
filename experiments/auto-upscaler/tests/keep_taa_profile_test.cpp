// upscale_composite.keep_taa_shader_hashes and upscale_composite.hdr.keep_taa_shader_hashes: the profile parser against
// the GTA VI profile and edited copies of it.
// Built with -fno-exceptions like Kyty, so a malformed list must be skipped without aborting.
//   keep_taa_profile_test <PPSA38500-01.002.001-4a8b2d1dc72d.json> <scratch dir>
// Build (from the repository root):
//   clang++ -std=c++20 -fno-exceptions -Isrc -I3rdparty/nlohmann_json/include \
//       experiments/auto-upscaler/tests/keep_taa_profile_test.cpp -o /tmp/keep_taa_profile_test
#include "graphics/native_gpu/upscaler/titleProfile.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using namespace NativeUpscaler::Profiles;

static int g_fail = 0;
#define CHECK(c)                                                              \
	do {                                                                      \
		if (!(c)) {                                                           \
			std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
			g_fail++;                                                         \
		}                                                                     \
	} while (0)

static TitleProfile FromJson(const std::string& dir, const char* name, const Json& j) {
	const std::string path = dir + "/" + name;
	std::ofstream(path) << j.dump();
	return LoadProfileFile(path.c_str());
}

int main(int argc, char** argv) {
	if (argc != 3) return 2;
	const TitleProfile gta = LoadProfileFile(argv[1]);
	CHECK(gta.taa && gta.taa_composite_table);
	// The pause/loading blur pyramid hashes (ac7b3d2a9e05ab85, 93d8e45d1163a218) are not
	// kept: they also run in normal in-game vehicle transitions and blur the image (#30).
	const std::vector<uint64_t> want = {0xf04bb0d015b87db4ull, 0xbf5294393cabf721ull, 0x5ce35234bfeffb1full};
	CHECK(gta.taa_keep_taa_hashes == want);

	std::ifstream     in(argv[1]);
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const Json        base = Json::parse(text, nullptr, false);
	CHECK(!base.is_discarded());
	const std::string dir = argv[2];

	Json j = base; // no list: empty, the composite route as before
	j["runtime"]["taa"]["upscale_composite"].erase("keep_taa_shader_hashes");
	TitleProfile p = FromJson(dir, "none.json", j);
	CHECK(p.taa_composite_table && p.taa_keep_taa_hashes.empty() && p.taa_composite_hash == gta.taa_composite_hash);

	j = base; // entries that are not hex strings are skipped, a 0x prefix is accepted
	j["runtime"]["taa"]["upscale_composite"]["keep_taa_shader_hashes"] = Json::array({"", 5, "zz", "0x1234", nullptr});
	p = FromJson(dir, "mixed.json", j);
	CHECK(p.taa_composite_table && p.taa_keep_taa_hashes == std::vector<uint64_t> {0x1234});

	j = base; // not an array: ignored
	j["runtime"]["taa"]["upscale_composite"]["keep_taa_shader_hashes"] = "f04bb0d015b87db4";
	p = FromJson(dir, "string.json", j);
	CHECK(p.taa_composite_table && p.taa_keep_taa_hashes.empty());

	j = base; // only read for a table composite
	j["runtime"]["taa"]["upscale_composite"]["kind"] = "scene_ui_bicubic_v1";
	p = FromJson(dir, "kind.json", j);
	CHECK(!p.taa_composite_table && p.taa_keep_taa_hashes.empty());

	// upscale_composite.hdr.keep_taa_shader_hashes: the HDR-only list, next to the plain one
	CHECK(gta.taa_composite_hash_hdr == 0x72d4117c259f8461ull && gta.taa_keep_taa_hashes_hdr.empty());

	j = base; // parsed as the plain list; the plain list and the HDR composite unchanged
	j["runtime"]["taa"]["upscale_composite"]["hdr"]["keep_taa_shader_hashes"] = Json::array({"aaaa", 7, "", "0x1234", nullptr, "zz"});
	p = FromJson(dir, "hdr.json", j);
	CHECK(p.taa_composite_table && p.taa_keep_taa_hashes == want && p.taa_composite_hash_hdr == gta.taa_composite_hash_hdr &&
	      p.taa_composite_scene_format_hdr == gta.taa_composite_scene_format_hdr);
	CHECK(p.taa_keep_taa_hashes_hdr == (std::vector<uint64_t> {0xaaaa, 0x1234}));

	j = base; // HDR list only, no plain list
	j["runtime"]["taa"]["upscale_composite"].erase("keep_taa_shader_hashes");
	j["runtime"]["taa"]["upscale_composite"]["hdr"]["keep_taa_shader_hashes"] = Json::array({"5ce35234bfeffb1f"});
	p = FromJson(dir, "hdr_only.json", j);
	CHECK(p.taa_keep_taa_hashes.empty() && p.taa_keep_taa_hashes_hdr == std::vector<uint64_t> {0x5ce35234bfeffb1full});

	j = base; // not an array: ignored
	j["runtime"]["taa"]["upscale_composite"]["hdr"]["keep_taa_shader_hashes"] = "aaaa";
	p = FromJson(dir, "hdr_string.json", j);
	CHECK(p.taa_composite_hash_hdr != 0 && p.taa_keep_taa_hashes_hdr.empty());

	j = base; // an "hdr" object the parser rejects (no shader_hash): none of its fields, the list included
	j["runtime"]["taa"]["upscale_composite"]["hdr"].erase("shader_hash");
	j["runtime"]["taa"]["upscale_composite"]["hdr"]["keep_taa_shader_hashes"] = Json::array({"aaaa"});
	p = FromJson(dir, "hdr_invalid.json", j);
	CHECK(p.taa_composite_hash_hdr == 0 && p.taa_keep_taa_hashes_hdr.empty() && p.taa_keep_taa_hashes == want);

	j = base; // at the composite's top level it is not the HDR list (the HDR one lives in "hdr")
	j["runtime"]["taa"]["upscale_composite"]["keep_taa_shader_hashes_hdr"] = Json::array({"aaaa"});
	p = FromJson(dir, "hdr_toplevel.json", j);
	CHECK(p.taa_keep_taa_hashes_hdr.empty() && p.taa_keep_taa_hashes == want);

	j = base; // only read for a table composite
	j["runtime"]["taa"]["upscale_composite"]["kind"] = "scene_ui_bicubic_v1";
	j["runtime"]["taa"]["upscale_composite"]["hdr"]["keep_taa_shader_hashes"] = Json::array({"aaaa"});
	p = FromJson(dir, "hdr_kind.json", j);
	CHECK(!p.taa_composite_table && p.taa_keep_taa_hashes_hdr.empty());

	std::printf("%s (%d failures)\n", g_fail ? "FAILED" : "OK", g_fail);
	return g_fail ? 1 : 0;
}
