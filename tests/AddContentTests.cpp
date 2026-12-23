// What a game is told of its add-ons (libs/libNpEntitlementAccess.cpp): its packages, and the entitlements that its title's shipped data names
// (beta/title-defaults, "addcont"). Mounting them is in KernelFileSystemTests.cpp.

#include "common/abi.h"
#include "common/additionalContent.h"
#include "libs/libs.h"
#include "loader/additionalContent.h"
#include "loader/symbolDatabase.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <unistd.h>

namespace Libs::LibNpEntitlementAccess {
void InitNet_1_NpEntitlementAccess(Loader::SymbolDatabase* symbols);
}

namespace {

int g_failures = 0;
#define CHECK(x)                                                                                                                                              \
	do {                                                                                                                                                      \
		if (!(x)) {                                                                                                                                           \
			std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #x);                                                                                          \
			g_failures++;                                                                                                                                     \
		}                                                                                                                                                     \
	} while (false)

struct Label {
	char data[17];
	char padding[3];
};
struct Info {
	Label    label;
	uint32_t package_type, download_status;
};
static_assert(sizeof(Info) == 28);

struct Told {
	std::string label;
	uint32_t    type, status;
	bool        operator==(const Told&) const = default;
};

class Game {
public:
	Game() {
		Libs::LibNpEntitlementAccess::InitNet_1_NpEntitlementAccess(&symbols_);
		list_ = reinterpret_cast<decltype(list_)>(symbols_.FindByNid("TFyU+KFBv54", Loader::SymbolType::Func)->vaddr);
		get_  = reinterpret_cast<decltype(get_)>(symbols_.FindByNid("xddD23+8TfQ", Loader::SymbolType::Func)->vaddr);
	}
	// All that the list has, each looked up by its label too.
	std::vector<Told> Asks() const {
		uint32_t count = 0;
		CHECK(list_(0, nullptr, 0, &count) == 0);
		std::vector<Info> info(count);
		CHECK(list_(0, info.data(), count, &count) == 0 && count == info.size());
		std::vector<Told> told;
		for (const auto& i: info) {
			Info one {};
			CHECK(get_(0, &i.label, &one) == 0 && std::memcmp(&one, &i, sizeof(one)) == 0);
			told.push_back({i.label.data, i.package_type, i.download_status});
		}
		return told;
	}
	bool Owns(const char* label) const {
		Label l {};
		std::strncpy(l.data, label, sizeof(l.data) - 1);
		Info one {};
		return get_(0, &l, &one) == 0;
	}

private:
	Loader::SymbolDatabase symbols_;
	int(KYTY_SYSV_ABI* list_)(uint32_t, Info*, uint32_t, uint32_t*) = nullptr;
	int(KYTY_SYSV_ABI* get_)(uint32_t, const Label*, Info*)         = nullptr;
};

const std::vector<Told> kShipped = {{"85y-je", 3, 4}, {"5d5c48", 3, 4}, {"_mtqu6", 3, 4}};

// The entitlements of one title's shipped data go to that title, and to no other.
void TestEachTitleItsOwn(const Game& game) {
	setenv("KYTY_TITLE_DEFAULTS_DIR", KYTY_TITLE_DEFAULTS, 1);
	Loader::AddContentLoad({}, {}, "PPSA04264");
	CHECK(game.Asks() == kShipped);
	for (const char* other: {"PPSA01341", "PPSA11111", ""}) { // (one with shipped data of its own, one without, none known)
		Loader::AddContentLoad({}, {}, other);
		CHECK(game.Asks().empty());
		CHECK(!game.Owns("85y-je"));
	}
}

void TestOrderAndTheUsersOwn(const Game& game) {
	Loader::AddContentLoad({}, {{.entitlement_label = "LICENSE000000001"}, {.entitlement_label = "5d5c48"}}, "PPSA04264");
	const auto told = game.Asks();
	CHECK(told.size() == 4 && told[0] == kShipped[0] && told[2] == kShipped[2]);
	CHECK(told.size() == 4 && told[1] == (Told {"5d5c48", 3, 0}) && told[3] == (Told {"LICENSE000000001", 3, 0}));
}

void TestTheFile(const std::filesystem::path& dir) {
	const auto read = [&](const char* text, std::string* problem) {
		std::ofstream(dir / "file.json") << text;
		return Common::ReadShippedAddContent(dir / "file.json", problem);
	};
	std::string problem;
	CHECK(read(R"({"env": {}})", &problem).empty() && problem.empty());
	CHECK(read("{", &problem).empty() && !problem.empty());
	CHECK(read(R"({"addcont": {}})", &problem).empty() && !problem.empty());
	const auto two = read(R"({"addcont": [{"label": "A"}, 5, {"label": ""}, {"label": "12345678901234567"}, {"label": "B", "package_type": -1},
	                          {"label": "C", "package_type": 2, "download_status": 1}]})",
	                      &problem);
	CHECK(!problem.empty()); // (said, and the good ones are taken)
	CHECK(two.size() == 2 && two[0].entitlement_label == "A" && !two[0].package_type && !two[0].download_status);
	CHECK(two.size() == 2 && two[1].entitlement_label == "C" && two[1].package_type == 2u && two[1].download_status == 1u);
	std::string many = R"({"addcont": [)";
	for (int i = 0; i < 65; i++) many += (i != 0 ? "," : "") + (R"({"label": ")" + std::to_string(i)) + "\"}";
	CHECK(read((many + "]}").c_str(), &problem).empty() && !problem.empty());
}

} // namespace

int main() {
	const auto dir = std::filesystem::temp_directory_path() / ("kyty-addcont-" + std::to_string(std::rand()) + "-" + std::to_string(getpid()));
	std::filesystem::create_directories(dir);
	const Game game;
	TestEachTitleItsOwn(game);
	TestOrderAndTheUsersOwn(game);
	TestTheFile(dir);
	std::filesystem::remove_all(dir);
	std::printf(g_failures == 0 ? "add_content_tests: ok\n" : "add_content_tests: %d failed\n", g_failures);
	return g_failures == 0 ? 0 : 1;
}
