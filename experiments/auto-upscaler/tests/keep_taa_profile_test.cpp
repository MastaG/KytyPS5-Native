// upscale_composite.keep_taa_shader_hashes and upscale_composite.hdr.keep_taa_shader_hashes: the profile parser against
// the PPSA38500 profile and edited copies of it.
// Built with -fno-exceptions like Kyty, so a malformed list must be skipped without aborting.
//   keep_taa_profile_test <PPSA38500-01.002.001-4a8b2d1dc72d.json> <scratch dir>
// Build (from the repository root):
//   clang++ -std=c++20 -fno-exceptions -Isrc -I3rdparty/nlohmann_json/include \
//       src/graphics/picture/titles/profileReader.cpp experiments/auto-upscaler/tests/keep_taa_profile_test.cpp -o /tmp/keep_taa_profile_test
#include "graphics/picture/titles/profileReader.h"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

using Json = nlohmann::json;
using Picture::Facts::TitleProfile;
using Picture::Titles::LoadProfile;

static int g_fail = 0;
#define CHECK(c)                                                              \
	do {                                                                      \
		if (!(c)) {                                                           \
			std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
			g_fail++;                                                         \
		}                                                                     \
	} while (0)

static Picture::Facts::LastPass       Pass(const TitleProfile& p) { return p.last_pass.value_or(Picture::Facts::LastPass {}); }
static Picture::Facts::LastPassShader HdrPass(const TitleProfile& p) { return Pass(p).hdr.value_or(Picture::Facts::LastPassShader {}); }
static std::vector<uint64_t>          KeepTaa(const TitleProfile& p) { return Pass(p).keep_taa; }
static std::vector<uint64_t>          KeepTaaHdr(const TitleProfile& p) { return Pass(p).keep_taa_hdr; }
static TitleProfile FromJson(const std::string& dir, const char* name, const Json& j) {
	const std::string path = dir + "/" + name;
	std::ofstream(path) << j.dump();
	return LoadProfile(path);
}

int main(int argc, char** argv) {
	if (argc != 3) return 2;
	const TitleProfile p38500 = LoadProfile(argv[1]);
	CHECK(p38500.taa && p38500.LastPassHasTable() && p38500.LastPassHasHdr());
	if (g_fail != 0) return 1;
	// The pause/loading blur pyramid hashes (ac7b3d2a9e05ab85, 93d8e45d1163a218) are not
	// kept: they also run in normal in-game vehicle transitions and blur the image (#30).
	const std::vector<uint64_t> want = {0xf04bb0d015b87db4ull, 0xbf5294393cabf721ull, 0x5ce35234bfeffb1full};
	CHECK(KeepTaa(p38500) == want);

	std::ifstream     in(argv[1]);
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	const Json        base = Json::parse(text, nullptr, false);
	CHECK(!base.is_discarded());
	const std::string dir = argv[2];

	Json j = base; // no list: empty, the composite route as before
	j["runtime"]["taa"]["upscale_composite"].erase("keep_taa_shader_hashes");
	TitleProfile p = FromJson(dir, "none.json", j);
	CHECK(p.LastPassHasTable() && KeepTaa(p).empty() && Pass(p).sdr.shader == Pass(p38500).sdr.shader);

	j = base; // entries that are not hex strings are skipped, a 0x prefix is accepted
	j["runtime"]["taa"]["upscale_composite"]["keep_taa_shader_hashes"] = Json::array({"", 5, "zz", "0x1234", nullptr});
	p = FromJson(dir, "mixed.json", j);
	CHECK(p.LastPassHasTable() && KeepTaa(p) == std::vector<uint64_t> {0x1234});

	j = base; // not an array: ignored
	j["runtime"]["taa"]["upscale_composite"]["keep_taa_shader_hashes"] = "f04bb0d015b87db4";
	p = FromJson(dir, "string.json", j);
	CHECK(p.LastPassHasTable() && KeepTaa(p).empty());

	j = base; // only read for a table composite
	j["runtime"]["taa"]["upscale_composite"]["kind"] = "scene_ui_bicubic_v1";
	p = FromJson(dir, "kind.json", j);
	CHECK(!p.LastPassHasTable() && KeepTaa(p).empty());

	// upscale_composite.hdr.keep_taa_shader_hashes: the HDR-only list, next to the plain one
	CHECK(HdrPass(p38500).shader == 0x72d4117c259f8461ull && KeepTaaHdr(p38500).empty());

	j = base; // parsed as the plain list; the plain list and the HDR composite unchanged
	j["runtime"]["taa"]["upscale_composite"]["hdr"]["keep_taa_shader_hashes"] = Json::array({"aaaa", 7, "", "0x1234", nullptr, "zz"});
	p = FromJson(dir, "hdr.json", j);
	CHECK(p.LastPassHasTable() && KeepTaa(p) == want && HdrPass(p).shader == HdrPass(p38500).shader &&
	      HdrPass(p).scene_format == HdrPass(p38500).scene_format);
	CHECK(KeepTaaHdr(p) == (std::vector<uint64_t> {0xaaaa, 0x1234}));

	j = base; // HDR list only, no plain list
	j["runtime"]["taa"]["upscale_composite"].erase("keep_taa_shader_hashes");
	j["runtime"]["taa"]["upscale_composite"]["hdr"]["keep_taa_shader_hashes"] = Json::array({"5ce35234bfeffb1f"});
	p = FromJson(dir, "hdr_only.json", j);
	CHECK(KeepTaa(p).empty() && KeepTaaHdr(p) == std::vector<uint64_t> {0x5ce35234bfeffb1full});

	j = base; // not an array: ignored
	j["runtime"]["taa"]["upscale_composite"]["hdr"]["keep_taa_shader_hashes"] = "aaaa";
	p = FromJson(dir, "hdr_string.json", j);
	CHECK(HdrPass(p).shader != 0 && KeepTaaHdr(p).empty());

	j = base; // an "hdr" object the parser rejects (no shader_hash): none of its fields, the list included
	j["runtime"]["taa"]["upscale_composite"]["hdr"].erase("shader_hash");
	j["runtime"]["taa"]["upscale_composite"]["hdr"]["keep_taa_shader_hashes"] = Json::array({"aaaa"});
	p = FromJson(dir, "hdr_invalid.json", j);
	CHECK(HdrPass(p).shader == 0 && KeepTaaHdr(p).empty() && KeepTaa(p) == want);

	j = base; // at the composite's top level it is not the HDR list (the HDR one lives in "hdr")
	j["runtime"]["taa"]["upscale_composite"]["keep_taa_shader_hashes_hdr"] = Json::array({"aaaa"});
	p = FromJson(dir, "hdr_toplevel.json", j);
	CHECK(KeepTaaHdr(p).empty() && KeepTaa(p) == want);

	j = base; // only read for a table composite
	j["runtime"]["taa"]["upscale_composite"]["kind"] = "scene_ui_bicubic_v1";
	j["runtime"]["taa"]["upscale_composite"]["hdr"]["keep_taa_shader_hashes"] = Json::array({"aaaa"});
	p = FromJson(dir, "hdr_kind.json", j);
	CHECK(!p.LastPassHasTable() && KeepTaaHdr(p).empty());

	std::printf("%s (%d failures)\n", g_fail ? "FAILED" : "OK", g_fail);
	return g_fail ? 1 : 0;
}
