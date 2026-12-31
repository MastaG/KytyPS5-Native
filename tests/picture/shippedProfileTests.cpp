// The profiles that Kyty ships (beta/title-profiles): each can be used, none has a field without effect, and the README there names every field.
#include "graphics/picture/titles/profileReader.h"

#include "graphics/picture/titles/profileFields.h"
#include "picture/check.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>

using namespace Picture;
using Json = nlohmann::json;

namespace {
std::string TextOf(const std::filesystem::path& path) {
	std::ifstream in(path);
	return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}
// Without the calibrations, the plans, the PSSR routes and the places of the render size that lie beside them.
std::vector<std::filesystem::path> Profiles() {
	std::vector<std::filesystem::path> out;
	for (const auto& e: std::filesystem::directory_iterator(KYTY_TITLE_PROFILES)) {
		const std::string name = e.path().filename().string();
		if (name.ends_with(".json") && !name.ends_with(".calibration.json") && !name.ends_with(".pssr.json") && !name.ends_with(".drs.json") && name.find("-render-") == std::string::npos) out.push_back(e.path());
	}
	return out;
}
// Calls `with` for each field that holds a value, by its full name.
template <class F>
void EachField(const Json& object, const std::string& before, F with) {
	for (const auto& [key, value]: object.items()) {
		if (Titles::Fields::IsRemark(key)) continue;
		if (value.is_object()) {
			EachField(value, before + key + ".", with);
		} else if (value.is_array() && !value.empty() && value[0].is_object()) {
			for (const auto& one: value) EachField(one, before + key + ".", with);
		} else {
			with(before + key);
		}
	}
}
} // namespace

PICTURE_TEST(ShippedProfilesAreRead) {
	CHECK(Profiles().size() >= 8);
	for (const auto& path: Profiles()) {
		std::vector<std::string> without_effect;
		const auto               p = Titles::LoadProfile(path.string(), &without_effect);
		if (!p.usable) std::fprintf(stderr, "%s: %s\n", path.c_str(), p.why.c_str());
		for (const auto& field: without_effect) std::fprintf(stderr, "%s: %s has no effect\n", path.c_str(), field.c_str());
		CHECK(p.usable && !p.outdated && without_effect.empty());
		// The run script and people find it by its name.
		const Json game = Json::parse(TextOf(path))["game"];
		CHECK(path.stem().string() == std::string(game["title_id"]) + "-" + std::string(game["version"]) + "-" + p.sha256.substr(0, 12) && p.sha256.size() == 64);
	}
}

PICTURE_TEST(ShippedProfilesHaveADescription) {
	const std::string readme = TextOf(std::string(KYTY_TITLE_PROFILES) + "/README.md");
	for (const auto& path: Profiles()) {
		EachField(Json::parse(TextOf(path))["runtime"], "", [&](const std::string& field) {
			const bool described = readme.find("`" + field + "`") != std::string::npos;
			if (!described) std::fprintf(stderr, "%s: %s is not in the README\n", path.c_str(), field.c_str());
			CHECK(described);
		});
	}
}

// A start plan is applied before the player sees anything, so it names one place: without source_base the loader looks for a base at which the
// bytes fit, and those of a plan with one write can be in the executable twice.
PICTURE_TEST(ShippedStartPlansNameTheirPlace) {
	int seen = 0;
	for (const auto& e: std::filesystem::directory_iterator(KYTY_TITLE_PROFILES)) {
		const std::string name = e.path().filename().string();
		if (!name.ends_with(".json") || name.find("-render-") == std::string::npos) continue;
		const Json plan = Json::parse(TextOf(e.path()));
		if (plan.value("source_base", "") != "0") std::fprintf(stderr, "%s: no source_base\n", name.c_str());
		CHECK(plan.value("source_base", "") == "0" && name.starts_with(std::string(plan["id"])));
		seen++;
	}
	CHECK(seen >= 24);
}

// The passes of PPSA38500 that need its own TAA. Not among them: ac7b3d2a9e05ab85 and 93d8e45d1163a218, which blur its pause and loading screens but
// also run while a vehicle is entered or left, where the game's TAA would show as a blurred picture (#30).
PICTURE_TEST(ShippedPassesThatKeepTheTaa) {
	int seen = 0;
	for (const auto& path: Profiles()) {
		if (!path.filename().string().starts_with("PPSA38500-")) continue;
		const auto p = Titles::LoadProfile(path.string());
		CHECK(p.last_pass->keep_taa == (std::vector<uint64_t> {0xf04bb0d015b87db4ull, 0xbf5294393cabf721ull, 0x5ce35234bfeffb1full}) && p.last_pass->keep_taa_hdr.empty());
		const auto& effects = p.last_pass->effects;
		CHECK(effects.shader == 0x781f417539455a5eull && effects.user_data == 2 && effects.bytes == 1240 && effects.scene == 1152);
		seen++;
	}
	CHECK(seen == 2);
}

// What a title's behaviour hangs on and no other test would miss: a value lost in an edit of a file reads as "not known".
PICTURE_TEST(ShippedProfilesHaveTheirFacts) {
	int fsr3 = 0, sizes = 0, taa = 0, draws = 0, rebuilt = 0, converted = 0, measured = 0, last = 0, hdr = 0, exact = 0, pro = 0, ways[3] = {};
	for (const auto& path: Profiles()) {
		const auto p = Titles::LoadProfile(path.string());
		fsr3 += p.fsr3 ? 1 : 0;
		sizes += p.render_sizes ? 1 : 0;
		taa += p.taa ? 1 : 0;
		draws += p.TaaIsDraw() ? 1 : 0;
		rebuilt += p.RebuildsMotion() ? 1 : 0;
		converted += p.taa && p.taa->converter ? 1 : 0;
		measured += p.calibration ? 1 : 0;
		last += p.last_pass ? 1 : 0;
		hdr += p.LastPassHasHdr() ? 1 : 0;
		exact += p.taa && p.taa->exact ? 1 : 0;
		pro += p.pssr.pro_packets && p.pssr.scene_pass.shader_hash != 0 ? 1 : 0;
		if (const auto& w = p.framegen.without_hud) ways[static_cast<int>(w->way)]++;
	}
	CHECK(fsr3 >= 1 && sizes == fsr3 && taa >= 7 && draws >= 2 && rebuilt >= 1 && converted >= 1 && measured >= 3);
	CHECK(last >= 3 && hdr >= 2 && exact >= 2 && pro >= 2 && ways[0] >= 1 && ways[1] >= 2 && ways[2] >= 2);
}
