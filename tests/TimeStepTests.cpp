#include "loader/timeStep.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

// The smallest time step a game takes (KYTY_REAL_TIME_STEP): the shipped entries can be read, the bytes are found once and lead to the
// number, and the number is lowered, kept low against the game's own writes and given back.

namespace {

using namespace Loader::TimeStep;

void Check(bool value, const char* message) {
	if (!value) {
		std::fprintf(stderr, "TimeStepTests: failed: %s\n", message);
		std::abort();
	}
}

std::optional<Place> Read(const std::string& text, std::string* problem) {
	const auto file = std::filesystem::temp_directory_path() / ("kyty-time-step-" + std::to_string(std::rand()) + ".json");
	std::ofstream(file) << text;
	const auto place = ReadPlace(file, problem);
	std::filesystem::remove(file);
	return place;
}

void TestEntries() {
	std::string problem;
	Check(!Read("{}", &problem) && problem.empty(), "no entry is no problem");
	const auto place = Read(R"({"time_step": {"find": "c7 05 ?? 01 02 03 04 05 06 07 08", "address_at": 11}})", &problem);
	Check(place && place->find.size() == 11 && place->find[2] == -1 && place->address_at == 11, "an entry");
	for (const char* bad: {"[]", R"({"time_step": 1})", R"({"time_step": {"find": "c7 05", "address_at": 0}})", R"({"time_step": {"find": "", "address_at": 0}})",
	                       R"({"time_step": {"find": "01 02 03 04 ?? 05 06 07 08", "address_at": 0}})", R"({"time_step": {"find": "01 02 03 04 05 06 07 08"}})",
	                       R"({"time_step": {"find": "01 02 03 04 05 06 07 08", "address_at": 9}})", R"({"time_step": {"find": "01 02 03 04 05 06 07 08", "address_at": -1}})",
	                       R"({"time_step": {"find": "01 02 03 04 05 06 07 0", "address_at": 0}})", R"({"time_step": {"find": "0102030405060708", "address_at": 0}})",
	                       R"({"time_step": {"find": "01 02 03 04 05 06 07 0g", "address_at": 0}})"}) {
		problem.clear();
		Check(!Read(bad, &problem) && !problem.empty(), bad);
	}
	int shipped = 0;
	for (const auto& e: std::filesystem::directory_iterator(KYTY_TITLE_DEFAULTS)) {
		if (e.path().extension() != ".json") continue;
		problem.clear();
		shipped += ReadPlace(e.path(), &problem) ? 1 : 0;
		Check(problem.empty(), e.path().c_str());
	}
	Check(shipped == 3, "the shipped entries");
}

// An image: code at 0x1000 (0x1000 bytes), numbers at 0x4000 (0x100 bytes).
struct Image {
	std::vector<uint8_t> bytes = std::vector<uint8_t>(0x5000);
	std::vector<Part>    parts = {{0x1000, 0x1000, true, false}, {0x4000, 0x100, false, true}};
	Place                place = {{0xc7, 0x05, -1, -1, -1, -1, 0x3e, 0xc3, 0xae, 0x39, 0xc5, 0xfa, 0x11, 0x05}, 14};

	void Use(uint64_t at, uint64_t number) {
		for (size_t i = 0; i < place.find.size(); i++) bytes[at + i] = place.find[i] < 0 ? 0x77 : static_cast<uint8_t>(place.find[i]);
		const auto away = static_cast<int32_t>(static_cast<int64_t>(number) - static_cast<int64_t>(at + place.address_at + 4));
		std::memcpy(&bytes[at + place.address_at], &away, 4);
	}
	std::optional<uint64_t> Find() const {
		std::string problem;
		const auto  number = FindNumber(bytes.data(), parts, place, &problem);
		Check(number.has_value() == problem.empty(), "a problem is said, and only then");
		return number;
	}
};

void TestSearch() {
	Image image;
	Check(!image.Find(), "not in the code");
	image.Use(0x1234, 0x4010);
	Check(image.Find() == 0x4010, "found");
	// Nearly the same bytes are another place.
	image.Use(0x1300, 0x4020);
	image.bytes[0x1301] = 0x06;
	Check(image.Find() == 0x4010, "the bytes around the known run count");
	image.Use(0x1300, 0x4020);
	Check(!image.Find(), "twice is not a place");

	image = {};
	image.Use(0x4080, 0x4010);
	Check(!image.Find(), "bytes that are no code");
	image = {};
	image.Use(0x1234, 0x4012);
	Check(!image.Find(), "not a float's address");
	image = {};
	image.Use(0x1234, 0x1800);
	Check(!image.Find(), "a number the game cannot write");
	image = {};
	image.Use(0x1234, 0x40fc);
	Check(image.Find() == 0x40fc, "the last number of the part");
	image = {};
	image.Use(0x1234, 0x4100);
	Check(!image.Find(), "behind the part");
	// The bytes at the code's very start and end; the address must lie in the code too.
	image = {};
	image.Use(0x1000, 0x4010);
	Check(image.Find() == 0x4010, "at the start");
	image = {};
	image.Use(0x2000 - 18, 0x4010);
	Check(image.Find() == 0x4010, "at the end");
	image = {};
	image.Use(0x2000 - 17, 0x4010);
	Check(!image.Find(), "cut off");
}

void TestKeep() {
	using Change                = Smallest::Change;
	constexpr float  kThirtieth = 1.0f / 30.0f;
	constexpr float  kFortieth  = 1.0f / 40.0f;
	constexpr double kCap60 = 1.0 / 60, kCap30 = 2.0 / 60, kCap20 = 3.0 / 60;
	const auto       bits = [](float f) { return std::bit_cast<uint32_t>(f); };

	uint32_t number = bits(kThirtieth);
	Smallest smallest(&number);
	for (const double frame: {0.0, kCap30, kCap20, 2.0 / 59}) {
		Check(smallest.Keep(frame) == Change::None && number == bits(kThirtieth) && !smallest.Low(), "the game's own rate or fewer frames");
	}
	Check(smallest.Keep(kCap60) == Change::Lowered && number == bits(kLow), "more frames");
	Check(smallest.Keep(kCap60) == Change::None && number == bits(kLow), "said once");
	number = bits(kThirtieth); // its settings were applied
	Check(smallest.Keep(kCap60) == Change::None && number == bits(kLow), "lowered again");
	Check(smallest.Keep(kCap30) == Change::GivenBack && number == bits(kThirtieth), "given back");
	Check(smallest.Keep(kCap60) == Change::Lowered, "and lowered in play");
	number = bits(kFortieth); // the game goes to its 40 fps mode: a flip every third of 120 vblanks
	Check(smallest.Keep(3.0 / 120) == Change::GivenBack && number == bits(kFortieth), "the last one it wrote is its own");
	Check(smallest.Keep(3.0 / 119) == Change::None && number == bits(kFortieth), "119.88 Hz");
	Check(smallest.Keep(2.0 / 120) == Change::Lowered && number == bits(kLow), "60 of its 40");
	Check(smallest.Keep(0.0) == Change::GivenBack && number == bits(kFortieth), "its own rate holds again");

	number = bits(kLow);
	Smallest patched(&number);
	Check(patched.Keep(kCap60) == Change::None && patched.Keep(kCap30) == Change::None && number == bits(kLow), "a player's patch stays");

	for (const float other: {0.0f, -1.0f, 5.0f, 0.001f, std::bit_cast<float>(0x7fc00000u)}) {
		number = bits(other);
		Smallest wrong(&number);
		Check(wrong.Keep(kCap60) == Change::NotANumber && number == bits(other), "no time step");
		number = bits(kThirtieth);
		Check(wrong.Keep(kCap60) == Change::None && number == bits(kThirtieth), "and left alone from then on");
	}
}

} // namespace

int main() {
	TestEntries();
	TestSearch();
	TestKeep();
	std::puts("TimeStepTests: OK");
	return 0;
}
