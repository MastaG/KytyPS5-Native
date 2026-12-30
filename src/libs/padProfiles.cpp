#include "libs/padProfiles.h"

#include "common/shippedFile.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Libs::Controller::PadProfiles {

const SourceInfo kSources[] = {
    {"South", "Bottom face button (Cross / A)", SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_AXIS_INVALID},
    {"East", "Right face button (Circle / B)", SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_AXIS_INVALID},
    {"West", "Left face button (Square / X)", SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_AXIS_INVALID},
    {"North", "Top face button (Triangle / Y)", SDL_GAMEPAD_BUTTON_NORTH, SDL_GAMEPAD_AXIS_INVALID},
    {"LeftShoulder", "Left bumper (L1)", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_AXIS_INVALID},
    {"RightShoulder", "Right bumper (R1)", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_AXIS_INVALID},
    {"LeftTrigger", "Left trigger (L2)", SDL_GAMEPAD_BUTTON_INVALID, SDL_GAMEPAD_AXIS_LEFT_TRIGGER},
    {"RightTrigger", "Right trigger (R2)", SDL_GAMEPAD_BUTTON_INVALID, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER},
    {"LeftStick", "Left stick click (L3)", SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_AXIS_INVALID},
    {"RightStick", "Right stick click (R3)", SDL_GAMEPAD_BUTTON_RIGHT_STICK, SDL_GAMEPAD_AXIS_INVALID},
    {"LeftPaddle1", "Back button, left upper (L4)", SDL_GAMEPAD_BUTTON_LEFT_PADDLE1, SDL_GAMEPAD_AXIS_INVALID},
    {"RightPaddle1", "Back button, right upper (R4)", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, SDL_GAMEPAD_AXIS_INVALID},
    {"LeftPaddle2", "Back button, left lower (L5)", SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, SDL_GAMEPAD_AXIS_INVALID},
    {"RightPaddle2", "Back button, right lower (R5)", SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, SDL_GAMEPAD_AXIS_INVALID},
    {"DpadUp", "D-pad up", SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_AXIS_INVALID},
    {"DpadDown", "D-pad down", SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_AXIS_INVALID},
    {"DpadLeft", "D-pad left", SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_AXIS_INVALID},
    {"DpadRight", "D-pad right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_AXIS_INVALID},
    {"Back", "Share / View", SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_AXIS_INVALID},
    {"Start", "Options / Menu", SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_AXIS_INVALID},
    {"Touchpad", "Touchpad click", SDL_GAMEPAD_BUTTON_TOUCHPAD, SDL_GAMEPAD_AXIS_INVALID},
    {"Misc1", "Extra button (mute, capture, QAM)", SDL_GAMEPAD_BUTTON_MISC1, SDL_GAMEPAD_AXIS_INVALID},
};
const int kSourceCount = static_cast<int>(std::size(kSources));

const TargetInfo kTargets[] = {
    {"", "Default"},          {"Disabled", "Nothing"},  {"Cross", "Cross"},       {"Circle", "Circle"},
    {"Square", "Square"},     {"Triangle", "Triangle"}, {"L1", "L1"},             {"R1", "R1"},
    {"L2", "L2"},             {"L2@191", "L2 at 75%"},  {"L2@128", "L2 at 50%"},  {"L2@64", "L2 at 25%"},
    {"R2", "R2"},             {"R2@191", "R2 at 75%"},  {"R2@128", "R2 at 50%"},  {"R2@64", "R2 at 25%"},
    {"L3", "L3"},             {"R3", "R3"},             {"Options", "Options"},   {"TouchPad", "Touchpad click"},
    {"Up", "D-pad up"},       {"Down", "D-pad down"},   {"Left", "D-pad left"},   {"Right", "D-pad right"},
    {"GyroToggle", "Tilt with right stick"}, // on / off; for a pad without a gyro
};
const int kTargetCount = static_cast<int>(std::size(kTargets));

namespace {

constexpr std::array<const char*, static_cast<size_t>(Strength::Count)> kStrengthKeys = {
    "vibration",        "trigger_effects", "speaker_volume", "trackpad_click",
    "light_brightness", "stick_dead_zone", "trigger_start",  "trigger_end",
    "grip",             "hand_angle"};
constexpr std::array<int, static_cast<size_t>(Strength::Count)> kStrengthMin = {0, 0, 0, 0, 10, 0, 0, 50, 0, 0};
constexpr std::array<int, static_cast<size_t>(Strength::Count)> kStrengthMax = {100, 100, 200, 200, 100, 30, 50, 100, 2, 60};
static_assert(kStrengthMax[static_cast<size_t>(Strength::HandAngle)] == -2 * kHandAngleLeast);
// What a file has is this much more than the value here, which is never negative: -1 is "no line".
constexpr int FileOffset(size_t i) {
	return i == static_cast<size_t>(Strength::HandAngle) ? kHandAngleLeast : 0;
}
constexpr std::array<const char*, static_cast<size_t>(Option::Count)> kOptionKeys = {"grip_speaker", "receiver_mono"};
constexpr const char*      kHeadsetKind  = "headset";
constexpr std::string_view kHeadsetKinds = "headset-";
// The Decky plugin has the same words (controllers.tsx kindName).
constexpr std::pair<std::string_view, const char*> kHeadsetLabels[] = {
    {"headset", "VR controllers"},
    {"headset-frame_controller_valve", "Steam Frame controllers"},
    {"headset-touch_controller", "Touch controllers"},
    {"headset-touch_controller_plus", "Touch Plus controllers"},
    {"headset-vive_controller", "Vive wands"},
    {"headset-index_controller", "Index controllers"},
    {"headset-motion_controller", "Windows Mixed Reality controllers"},
    {"headset-mixed_reality_controller", "HP Reverb G2 controllers"},
    {"headset-pico_neo3_controller", "Pico Neo 3 controllers"},
    {"headset-pico4_controller", "Pico 4 controllers"},
    {"headset-pico_ultra_controller_bd", "Pico 4 Ultra controllers"},
};
// Bounds: profiles kept (kinds seen in this run), mapping lines per layer, lines of other games kept per file.
constexpr size_t kMaxProfiles   = 16;
constexpr size_t kMaxMapLines   = 64;
constexpr size_t kMaxOtherLines = 1024;

using Strengths = std::array<int, static_cast<size_t>(Strength::Count)>;
using Options   = std::array<int, static_cast<size_t>(Option::Count)>;

template <typename A>
A Unset() {
	A a {};
	a.fill(-1);
	return a;
}

struct Profile {
	Strengths strength       = Unset<Strengths>(); // every game; -1: no line
	Options   option         = Unset<Options>();
	Strengths title_strength = Unset<Strengths>(); // this game ("<title>.<key>" lines)
	Options   title_option   = Unset<Options>();
	Strengths shipped_strength = Unset<Strengths>(); // this game, from its defaults (read-only)
	std::map<std::string, std::string, std::less<>>        all;   // source -> target, every game
	std::map<std::string, std::string, std::less<>>        title; // source -> target, this game
	std::map<std::string, std::string, std::less<>>        shipped; // source -> target, this game, shipped (read-only)
	std::vector<std::string>                               other; // other games' lines, unknown keys
};

std::mutex                                                 g_mutex;
std::map<std::string, Profile, std::less<>>                g_profiles;
std::unordered_map<int, std::string>                       g_pad_kinds;
std::atomic<uint64_t>                                      g_revision {1};

std::string ReadTitle() {
	const char* path = std::getenv("KYTY_MENU_SETTINGS");
	if (path == nullptr || path[0] == '\0') {
		return {};
	}
	std::string name = std::filesystem::path(path).filename().string();
	const bool  ok   = !name.empty() && name.size() <= 16 &&
	                std::all_of(name.begin(), name.end(), [](char c) {
		                return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
	                });
	return ok ? name : std::string {};
}

std::string& TitleStore() {
	static std::string title = ReadTitle();
	return title;
}

std::filesystem::path Directory() {
	if (const char* dir = std::getenv("KYTY_PAD_PROFILES"); dir != nullptr && dir[0] != '\0') {
		return dir;
	}
	if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && xdg[0] != '\0') {
		return std::filesystem::path(xdg) / "KytyPS5-Native" / "controllers";
	}
	const char* home = std::getenv("HOME");
	return std::filesystem::path(home != nullptr ? home : ".") / ".config" / "KytyPS5-Native" / "controllers";
}

// The "controllers" block of the game's title-defaults file for this kind; anything else in the file is skipped.
void LoadShipped(const std::string& kind, Profile& p) {
	auto&       shipped = p.shipped;
	const auto& title   = TitleStore();
	if (title.empty()) {
		return;
	}
	const auto file = Common::TitleDefaultsFile(title);
	if (file.empty()) {
		return;
	}
	std::ifstream in(file);
	const auto    doc = nlohmann::json::parse(in, nullptr, false);
	if (doc.is_discarded() || !doc.is_object()) {
		std::fprintf(stderr, "pad: %s is not a JSON object, its controller defaults are ignored\n", file.c_str());
		return;
	}
	const auto controllers = doc.find("controllers");
	if (controllers == doc.end() || !controllers->is_object()) {
		return;
	}
	auto block = controllers->find(kind);
	if (block == controllers->end() && IsHeadset(kind)) {
		block = controllers->find(kHeadsetKind);
	}
	if (block == controllers->end() || !block->is_object()) {
		return;
	}
	int strengths = 0;
	for (const auto& [source, target]: block->items()) {
		const auto i = static_cast<size_t>(std::find(kStrengthKeys.begin(), kStrengthKeys.end(), source) - kStrengthKeys.begin());
		if (i == static_cast<size_t>(Strength::Grip) || i == static_cast<size_t>(Strength::HandAngle)) { // no others: a pad's strengths are the player's alone
			const int64_t value = target.is_number_integer() ? target.get<int64_t>() - FileOffset(i) : -1;
			if (value >= kStrengthMin[i] && value <= kStrengthMax[i]) {
				p.shipped_strength[i] = static_cast<int>(value);
				strengths++;
			} else {
				std::fprintf(stderr, "pad: %s: %s of %s is no whole number from %d to %d, ignored\n", file.c_str(), source.c_str(), kind.c_str(), kStrengthMin[i] + FileOffset(i),
				             kStrengthMax[i] + FileOffset(i));
			}
			continue;
		}
		if (shipped.size() >= kMaxMapLines) {
			continue;
		}
		if (!source.empty() && target.is_string() && !target.get_ref<const std::string&>().empty()) {
			shipped[source] = target.get<std::string>();
		}
	}
	if (!shipped.empty() || strengths != 0) {
		std::fprintf(stderr, "pad: %zu %s controller default(s) for %s from %s\n", shipped.size() + static_cast<size_t>(strengths), kind.c_str(),
		             title.c_str(), file.c_str());
	}
}

Profile Load(const std::string& kind) {
	Profile         p;
	std::error_code ec;
	auto            file = Directory() / kind;
	if (IsHeadset(kind) && !std::filesystem::exists(file, ec)) {
		file = Directory() / kHeadsetKind;
	}
	std::ifstream in(file);
	std::string   line;
	const auto&   title        = TitleStore();
	const auto    title_prefix = title.empty() ? std::string {} : title + ".map.";
	while (std::getline(in, line)) {
		while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
			line.pop_back();
		}
		if (line.empty() || line[0] == '#') {
			continue;
		}
		const auto eq = line.find('=');
		if (eq == std::string::npos) {
			continue;
		}
		const std::string_view key(line.data(), eq);
		const std::string      value = line.substr(eq + 1);
		bool                   used  = false;
		// "<title>.<key>": this game's strength or switch. Other games' lines fall through to other.
		std::string_view setting  = key;
		bool             for_game = false;
		if (!title.empty() && key.size() > title.size() + 1 && key.substr(0, title.size()) == title &&
		    key[title.size()] == '.') {
			setting  = key.substr(title.size() + 1);
			for_game = true;
		}
		auto& strength = for_game ? p.title_strength : p.strength;
		auto& option   = for_game ? p.title_option : p.option;
		for (size_t i = 0; i < kStrengthKeys.size(); i++) {
			if (setting == kStrengthKeys[i]) {
				char*      end = nullptr;
				const long v   = std::strtol(value.c_str(), &end, 10) - FileOffset(i);
				if (end != value.c_str() && *end == '\0' && v >= kStrengthMin[i] && v <= kStrengthMax[i]) {
					strength[i] = static_cast<int>(v);
				} else {
					std::fprintf(stderr, "pad: %s: '%s' ignored (%d-%d)\n", kind.c_str(), line.c_str(), kStrengthMin[i] + FileOffset(i),
					             kStrengthMax[i] + FileOffset(i));
				}
				used = true;
			}
		}
		for (size_t i = 0; i < kOptionKeys.size(); i++) {
			if (setting == kOptionKeys[i]) {
				if (value == "0" || value == "1") {
					option[i] = value[0] - '0';
				} else {
					std::fprintf(stderr, "pad: %s: '%s' ignored (0 or 1)\n", kind.c_str(), line.c_str());
				}
				used = true;
			}
		}
		if (used) {
			continue;
		}
		if (key.substr(0, 4) == "map." && key.size() > 4 && !value.empty()) {
			if (p.all.size() < kMaxMapLines) {
				p.all[std::string(key.substr(4))] = value;
			}
		} else if (!title_prefix.empty() && key.substr(0, title_prefix.size()) == title_prefix &&
		           key.size() > title_prefix.size() && !value.empty()) {
			if (p.title.size() < kMaxMapLines) {
				p.title[std::string(key.substr(title_prefix.size()))] = value;
			}
		} else if (p.other.size() < kMaxOtherLines) {
			p.other.push_back(line);
		}
	}
	const int game_lines =
	    static_cast<int>(std::count_if(p.title_strength.begin(), p.title_strength.end(), [](int v) { return v >= 0; }) +
	                     std::count_if(p.title_option.begin(), p.title_option.end(), [](int v) { return v >= 0; }));
	if (game_lines > 0) {
		std::fprintf(stderr, "pad: %s: per-game strengths and switches for %s: %d line(s)\n", kind.c_str(), title.c_str(),
		             game_lines);
	}
	return p;
}

void Save(const std::string& kind, const Profile& p) {
	std::error_code ec;
	const auto      dir = Directory();
	std::filesystem::create_directories(dir, ec);
	const auto path = dir / kind;
	auto       tmp  = path;
	tmp += ".new";
	FILE* f = std::fopen(tmp.c_str(), "w");
	if (f == nullptr) {
		std::fprintf(stderr, "pad: cannot write %s\n", tmp.c_str());
		return;
	}
	std::fprintf(f, "# KytyPS5-Native controller profile for %s; the Home menu writes it (format: libs/padProfiles.h).\n",
	             KindLabel(kind).c_str());
	for (size_t i = 0; i < kStrengthKeys.size(); i++) {
		if (p.strength[i] >= 0) {
			std::fprintf(f, "%s=%d\n", kStrengthKeys[i], p.strength[i] + FileOffset(i));
		}
	}
	for (size_t i = 0; i < kOptionKeys.size(); i++) {
		if (p.option[i] >= 0) {
			std::fprintf(f, "%s=%d\n", kOptionKeys[i], p.option[i]);
		}
	}
	for (const auto& [source, target]: p.all) {
		std::fprintf(f, "map.%s=%s\n", source.c_str(), target.c_str());
	}
	const auto& title = TitleStore();
	if (!title.empty()) {
		for (size_t i = 0; i < kStrengthKeys.size(); i++) {
			if (p.title_strength[i] >= 0) {
				std::fprintf(f, "%s.%s=%d\n", title.c_str(), kStrengthKeys[i], p.title_strength[i] + FileOffset(i));
			}
		}
		for (size_t i = 0; i < kOptionKeys.size(); i++) {
			if (p.title_option[i] >= 0) {
				std::fprintf(f, "%s.%s=%d\n", title.c_str(), kOptionKeys[i], p.title_option[i]);
			}
		}
	}
	for (const auto& [source, target]: p.title) {
		std::fprintf(f, "%s.map.%s=%s\n", title.c_str(), source.c_str(), target.c_str());
	}
	for (const auto& line: p.other) {
		std::fprintf(f, "%s\n", line.c_str());
	}
	if (std::fclose(f) == 0) {
		std::filesystem::rename(tmp, path, ec);
	}
	if (ec) {
		std::fprintf(stderr, "pad: cannot write %s\n", path.c_str());
	}
}

// Caller holds g_mutex. Null when the pad is unknown.
Profile* ProfileOf(int id) {
	const auto kind = g_pad_kinds.find(id);
	if (kind == g_pad_kinds.end()) {
		return nullptr;
	}
	const auto it = g_profiles.find(kind->second);
	return it != g_profiles.end() ? &it->second : nullptr;
}

void Changed(int id, const Profile& p) {
	Save(g_pad_kinds[id], p);
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

// Caller holds g_mutex. This game's line when there is one, else the line for every game.
template <typename A>
int Effective(const A& title, const A& all, size_t i) {
	return title[i] >= 0 ? title[i] : all[i];
}

// Caller holds g_mutex. title: this game's layer (refused without a title), else the layer for every game.
void SetStrengthLocked(int id, Profile& p, size_t i, bool title, int percent) {
	if (title && TitleStore().empty()) {
		return;
	}
	(title ? p.title_strength : p.strength)[i] = percent < 0 ? -1 : std::clamp(percent, kStrengthMin[i], kStrengthMax[i]);
	Changed(id, p);
}

void SetOptionLocked(int id, Profile& p, size_t i, bool title, int value) {
	if (title && TitleStore().empty()) {
		return;
	}
	(title ? p.title_option : p.option)[i] = value < 0 ? -1 : std::min(value, 1);
	Changed(id, p);
}

} // namespace

bool IsHeadset(std::string_view kind) {
	return kind == kHeadsetKind || kind.starts_with(kHeadsetKinds);
}

std::string KindFor(uint16_t vendor, uint16_t product, SDL_GamepadType type) {
	if (vendor == 0x28de) {
		return "steam";
	}
	if (type == SDL_GAMEPAD_TYPE_PS5) {
		return "dualsense";
	}
	if (type == SDL_GAMEPAD_TYPE_XBOX360 || type == SDL_GAMEPAD_TYPE_XBOXONE) {
		return "xbox";
	}
	char kind[24];
	std::snprintf(kind, sizeof(kind), "usb-%04x-%04x", vendor, product);
	return kind;
}

std::string KindLabel(std::string_view kind) {
	if (kind == "steam") {
		return "Steam Controllers";
	}
	if (kind == "dualsense") {
		return "DualSense controllers";
	}
	if (kind == "xbox") {
		return "Xbox controllers";
	}
	if (IsHeadset(kind)) {
		for (const auto& [of, label]: kHeadsetLabels) {
			if (kind == of) {
				return label;
			}
		}
		std::string name(kind.substr(kHeadsetKinds.size())); // (by the name they give themselves, for no list here can have all)
		std::replace(name.begin(), name.end(), '_', ' ');
		return "VR controllers (" + name + ")";
	}
	return "controllers with USB id " + std::string(kind.size() > 4 ? kind.substr(4) : kind);
}

static void NoteKind(int id, std::string kind) {
	std::scoped_lock lock(g_mutex);
	if (g_profiles.find(kind) == g_profiles.end()) {
		if (g_profiles.size() >= kMaxProfiles) {
			// Drop a profile no connected pad uses; it is read again if its pad comes back.
			for (auto it = g_profiles.begin(); it != g_profiles.end(); ++it) {
				if (std::none_of(g_pad_kinds.begin(), g_pad_kinds.end(),
				                 [&](const auto& pad) { return pad.second == it->first; })) {
					g_profiles.erase(it);
					break;
				}
			}
		}
		auto profile = Load(kind);
		LoadShipped(kind, profile);
		g_profiles.emplace(kind, std::move(profile));
	}
	// No revision change for a new pad: noting it changes no other pad's mapping. One that becomes another kind has another mapping.
	auto& now = g_pad_kinds[id];
	if (!now.empty() && now != kind) {
		g_revision.fetch_add(1, std::memory_order_acq_rel);
	}
	now = std::move(kind);
}

void NotePad(int id, uint16_t vendor, uint16_t product, SDL_GamepadType type) {
	NoteKind(id, KindFor(vendor, product, type));
}

// It becomes a file's name, and comes from another machine: small letters, digits and _ alone, as OpenXR has them.
void NoteHeadset(int id, std::string_view which) {
	const bool can = !which.empty() && which.size() <= 40 && std::all_of(which.begin(), which.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
	NoteKind(id, can ? std::string(kHeadsetKinds).append(which) : std::string(kHeadsetKind));
}

void ForgetPad(int id) {
	std::scoped_lock lock(g_mutex);
	g_pad_kinds.erase(id);
}

std::string PadKind(int id) {
	std::scoped_lock lock(g_mutex);
	const auto       it = g_pad_kinds.find(id);
	return it != g_pad_kinds.end() ? it->second : std::string {};
}

const std::string& Title() {
	return TitleStore();
}

int StrengthPercent(int id, Strength strength) {
	std::scoped_lock lock(g_mutex);
	const auto*      p = ProfileOf(id);
	const auto       i = static_cast<size_t>(strength);
	return p == nullptr ? -1 : p->title_strength[i] < 0 && p->shipped_strength[i] >= 0 ? p->shipped_strength[i] : Effective(p->title_strength, p->strength, i);
}

int ShippedStrength(int id, Strength strength) {
	std::scoped_lock lock(g_mutex);
	const auto*      p = ProfileOf(id);
	return p != nullptr ? p->shipped_strength[static_cast<size_t>(strength)] : -1;
}

int HandAngle(int id) {
	const int value = StrengthPercent(id, Strength::HandAngle);
	return value < 0 ? 0 : value + kHandAngleLeast;
}

void SetStrengthPercent(int id, Strength strength, int percent) {
	std::scoped_lock lock(g_mutex);
	auto*            p = ProfileOf(id);
	if (p == nullptr) {
		return;
	}
	SetStrengthLocked(id, *p, static_cast<size_t>(strength), false, percent);
}

int StrengthPercentIn(int id, Strength strength, bool title) {
	std::scoped_lock lock(g_mutex);
	const auto*      p = ProfileOf(id);
	return p != nullptr ? (title ? p->title_strength : p->strength)[static_cast<size_t>(strength)] : -1;
}

void SetStrengthPercentIn(int id, Strength strength, bool title, int percent) {
	std::scoped_lock lock(g_mutex);
	if (auto* p = ProfileOf(id); p != nullptr) {
		SetStrengthLocked(id, *p, static_cast<size_t>(strength), title, percent);
	}
}

int OptionValue(int id, Option option) {
	std::scoped_lock lock(g_mutex);
	const auto*      p = ProfileOf(id);
	return p != nullptr ? Effective(p->title_option, p->option, static_cast<size_t>(option)) : -1;
}

void SetOptionValue(int id, Option option, int value) {
	std::scoped_lock lock(g_mutex);
	auto*            p = ProfileOf(id);
	if (p == nullptr) {
		return;
	}
	SetOptionLocked(id, *p, static_cast<size_t>(option), false, value);
}

int OptionValueIn(int id, Option option, bool title) {
	std::scoped_lock lock(g_mutex);
	const auto*      p = ProfileOf(id);
	return p != nullptr ? (title ? p->title_option : p->option)[static_cast<size_t>(option)] : -1;
}

void SetOptionValueIn(int id, Option option, bool title, int value) {
	std::scoped_lock lock(g_mutex);
	if (auto* p = ProfileOf(id); p != nullptr) {
		SetOptionLocked(id, *p, static_cast<size_t>(option), title, value);
	}
}

std::string Target(int id, std::string_view source) {
	std::scoped_lock lock(g_mutex);
	const auto*      p = ProfileOf(id);
	if (p == nullptr) {
		return {};
	}
	if (const auto it = p->title.find(source); it != p->title.end()) {
		return it->second;
	}
	if (const auto it = p->shipped.find(source); it != p->shipped.end()) {
		return it->second;
	}
	const auto it = p->all.find(source);
	return it != p->all.end() ? it->second : std::string {};
}

std::string ShippedTarget(int id, std::string_view source) {
	std::scoped_lock lock(g_mutex);
	const auto*      p = ProfileOf(id);
	if (p == nullptr) {
		return {};
	}
	const auto it = p->shipped.find(source);
	return it != p->shipped.end() ? it->second : std::string {};
}

std::string TargetIn(int id, std::string_view source, bool title) {
	std::scoped_lock lock(g_mutex);
	const auto*      p = ProfileOf(id);
	if (p == nullptr) {
		return {};
	}
	const auto& layer = title ? p->title : p->all;
	const auto  it    = layer.find(source);
	return it != layer.end() ? it->second : std::string {};
}

void SetTarget(int id, std::string_view source, bool title, std::string_view target) {
	std::scoped_lock lock(g_mutex);
	auto*            p = ProfileOf(id);
	if (p == nullptr || source.empty() || (title && TitleStore().empty())) {
		return;
	}
	auto& layer = title ? p->title : p->all;
	if (target.empty()) {
		if (const auto it = layer.find(source); it != layer.end()) {
			layer.erase(it);
		}
	} else if (layer.size() < kMaxMapLines || layer.find(source) != layer.end()) {
		layer[std::string(source)] = std::string(target);
	}
	Changed(id, *p);
}

void ResetMapping(int id, bool title) {
	std::scoped_lock lock(g_mutex);
	auto*            p = ProfileOf(id);
	if (p == nullptr) {
		return;
	}
	(title ? p->title : p->all).clear();
	Changed(id, *p);
}

bool HasMapping(int id) {
	std::scoped_lock lock(g_mutex);
	const auto*      p = ProfileOf(id);
	return p != nullptr && (!p->all.empty() || !p->title.empty() || !p->shipped.empty());
}

uint64_t Revision() {
	return g_revision.load(std::memory_order_acquire);
}

void ResetForTests() {
	std::scoped_lock lock(g_mutex);
	g_profiles.clear();
	g_pad_kinds.clear();
	TitleStore() = ReadTitle();
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

} // namespace Libs::Controller::PadProfiles
