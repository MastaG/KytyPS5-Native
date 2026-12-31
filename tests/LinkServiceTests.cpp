// KytyLink's service (src/link_service): the list of titles, their pictures, starting and ending one by the real run script with a program in place of the emulator, of Steam and of systemd;
// and all of it together as a program of its own, with an app of the library's at its door, over this machine's loopback.
#include "common/archive.h"
#include "graphics/presentation/link/setupThere.h"
#include "link_service/bc7.h"
#include "link_service/gamePicture.h"
#include "link_service/machineTitles.h"
#include "link_service/program.h"
#include "link_service/service.h"
#include "link_service/smallPicture.h"
#include "link_service/steamArt.h"
#include "link_service/steamHere.h"
#include "link_service/titleArt.h"
#include "link_service/titleList.h"
#include "link_service/titleRun.h"
#include "link_steam/steamProgram.h"
#include "protocol/library.h"
#include "session/line.h"
#include "session/secretFile.h"
#include "session/titleAtService.h"
#include "sideBySide.h"
#include "transport/sleeper.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <malloc.h>
#include <netinet/in.h>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBIWDEF static inline
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#include "stb_image.h"

using namespace Libs::LinkService;
namespace fs = std::filesystem;
using KytyLink::ArtKind;
using KytyLink::ArtLack;
using KytyLink::ArtSize;
using KytyLink::NowUs;
using KytyLink::PlayOn;
using KytyLink::RunAnswer;
using KytyLink::RunEnd;
using KytyLink::RunStep;

// The entry "Steam" is in this build (link_steam/steamProgram.cpp). Its program is a made-up one here.
bool Libs::LinkSteam::IsInThisBuild() {
	return true;
}
bool Libs::LinkSteam::IsSteamInFront() {
	return false;
}

// What is said on the TV (systemOverlay.cpp): the service has none.
namespace Libs::Graphics {
void NotifySystemMessage(std::string_view, std::string_view) { std::abort(); }
} // namespace Libs::Graphics

namespace {

#define CHECK(x)                                                                                                       \
	do {                                                                                                               \
		if (!(x)) {                                                                                                    \
			std::printf("LinkServiceTests.cpp:%d: failed: %s\n", __LINE__, #x);                                        \
			std::fflush(stdout);                                                                                       \
			g_failed();                                                                                                \
			std::_Exit(1);                                                                                             \
		}                                                                                                              \
	} while (false)
std::function<void()> g_failed = [] {};

// So long is waited for something that has to come: only what hangs takes that. Real scripts start here, and on a busy machine each of their programs takes its time.
constexpr int COMES = 30000;

bool Within(int ms, const std::function<bool()>& is) {
	for (const auto end = NowUs() + static_cast<uint64_t>(ms) * 1000; NowUs() < end;) {
		if (is()) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
	return is();
}

std::string TextIn(const fs::path& file) {
	std::ostringstream text;
	text << std::ifstream(file).rdbuf(); // (which takes it for the end when the process of a file in /proc has gone meanwhile)
	return text.str();
}
void Put(const fs::path& file, const std::string& text, unsigned mode = 0600) {
	fs::create_directories(file.parent_path());
	const fs::path made = file.string() + ".put";
	std::ofstream(made, std::ios::trunc | std::ios::binary) << text;
	(void)chmod(made.c_str(), mode);
	fs::rename(made, file);
}
size_t Count(const std::string& in, const std::string& what) {
	size_t count = 0;
	for (size_t at = 0; (at = in.find(what, at)) != std::string::npos; at += what.size()) {
		count++;
	}
	return count;
}

struct Folder {
	fs::path at;
	explicit Folder(const char* name): at(fs::temp_directory_path() / ("link-service-" + std::string(name) + "-" + std::to_string(getpid()))) {
		fs::remove_all(at);
		fs::create_directories(at);
	}
	~Folder() {
		std::error_code ignored;
		fs::remove_all(at, ignored);
	}
};

KytyLink::TitleId Id(const char* text) {
	KytyLink::TitleId id {};
	std::strcpy(id.data(), text);
	return id;
}

// ---- The list

void TheList() {
	std::string why;
	const auto  list = TitlesFrom(R"({"version": 1, "titles": [
		{"id": "MADE00001", "name": "Made-up", "path": "/games/made up's \"one\" $HOME", "steam": "12345678901234567890", "options": ["--keep-steam", "--launcher", "--addcont-dir=/a b", 7, "--console-language=4"], "vr": true, "last_played": 1790000000, "more": {}},
		{"id": "../x", "path": "/a"}, {"id": "MADE00002", "path": "relative"}, {"id": "MADE00003"}, 5, {"id": "MADE00001", "path": "/again"},
		{"id": "MADE00004", "path": "/b", "steam": "0"}, {"id": "MADE00005", "path": "/b", "steam": "12; rm"}, {"id": "MADE00006", "path": "/b", "steam": "99999999999999999999"},
		{"id": "MADE00007", "name": "a\u0007b\u202ec", "path": "/c", "last_played": -5, "vr": "yes"}]})",
	                             why);
	CHECK(list && list->size() == 2);
	const auto& one = (*list)[0];
	CHECK(one.id == Id("MADE00001") && one.name == "Made-up" && one.path == "/games/made up's \"one\" $HOME" && one.steam == "12345678901234567890" && one.vr && one.last_played_s == 1790000000);
	CHECK((one.options == std::vector<std::string> {"--keep-steam", "--addcont-dir=/a b", "--console-language=4"}));
	const auto& two = (*list)[1];
	CHECK(two.id == Id("MADE00007") && two.name == "abc" && two.steam.empty() && !two.vr && two.last_played_s == 0 && two.options.empty());
	for (const char* wrong: {"", "{", "[]", "{}", R"({"version": 2, "titles": []})", R"({"version": 1, "titles": {}})", R"({"titles": []})"}) {
		CHECK(!TitlesFrom(wrong, why) && !why.empty());
	}
	std::string many = R"({"version": 1, "titles": [)";
	for (int i = 0; i < 1100; i++) {
		many += (i != 0 ? "," : "") + std::string(R"({"id": "MANY)") + std::to_string(i) + R"(", "path": "/x"})";
	}
	CHECK(TitlesFrom(many + "]}", why)->size() == KytyLink::MOST_TITLES);

	const Folder   folder("list");
	const fs::path file = folder.at / "titles.json";
	const auto     read = [&] {
        why.clear();
        return ReadTitles(file, why).has_value();
	};
	const uint64_t none = MarkOfFile(file);
	CHECK(!read() && !why.empty());
	Put(file, R"({"version": 1, "titles": []})", 0644);
	CHECK(read() && MarkOfFile(file) != none);
	const uint64_t before = MarkOfFile(file);
	Put(file, R"({"version": 1, "titles": []})", 0644);
	CHECK(MarkOfFile(file) != before); // (written anew)
	(void)chmod(file.c_str(), 0666);
	CHECK(!read() && why.find("somebody else") != std::string::npos);
	Put(file, std::string(MOST_LIST_BYTES + 1, ' '));
	CHECK(!read() && why.find("too long") != std::string::npos);
	fs::rename(file, folder.at / "elsewhere");
	fs::create_symlink(folder.at / "elsewhere", file);
	CHECK(!read());
	fs::remove(file);
	fs::create_directory(file);
	CHECK(!read());
}

// ---- Pictures

void Append(void* to, void* data, int size) {
	static_cast<std::string*>(to)->append(static_cast<const char*>(data), static_cast<size_t>(size));
}
// `colour`: of a pixel, four bytes.
std::string Png(int width, int height, int channels, const std::function<std::array<uint8_t, 4>(int, int)>& colour) {
	std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * static_cast<size_t>(channels));
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			const auto c = colour(x, y);
			std::copy_n(c.begin(), channels, &pixels[(static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * static_cast<size_t>(channels)]);
		}
	}
	std::string png;
	stbi_write_png_compression_level = 1;
	CHECK(stbi_write_png_to_func(Append, &png, width, height, channels, pixels.data(), width * channels) != 0);
	return png;
}
std::array<uint8_t, 4> Quarters(int x, int y, int width, int height) { // red, green, blue, white
	return x < width / 2 ? (y < height / 2 ? std::array<uint8_t, 4> {255, 0, 0, 255} : std::array<uint8_t, 4> {0, 0, 255, 255})
	                     : (y < height / 2 ? std::array<uint8_t, 4> {0, 255, 0, 255} : std::array<uint8_t, 4> {255, 255, 255, 255});
}
PictureBytes From(const std::string& text) {
	return [&text, at = size_t {0}](uint8_t* into, size_t size) mutable {
		const size_t some = std::min({size, text.size() - at, size_t {60000}});
		std::memcpy(into, text.data() + at, some);
		at += some;
		return some;
	};
}
struct Seen {
	int                  width = 0, height = 0, channels = 0;
	std::vector<uint8_t> pixels; // four bytes each
	std::array<int, 4>   At(int x, int y) const {
        const auto* p = &pixels[(static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4];
        return {p[0], p[1], p[2], p[3]};
	}
};
std::string g_why; // what the last Make said
Seen Look(std::span<const uint8_t> file) {
	Seen  seen;
	auto* pixels = stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &seen.width, &seen.height, &seen.channels, 4);
	CHECK(pixels != nullptr);
	seen.pixels.assign(pixels, pixels + static_cast<size_t>(seen.width) * static_cast<size_t>(seen.height) * 4);
	stbi_image_free(pixels);
	return seen;
}
bool Near(const std::array<int, 4>& a, const std::array<int, 4>& b, int by) {
	return std::abs(a[0] - b[0]) <= by && std::abs(a[1] - b[1]) <= by && std::abs(a[2] - b[2]) <= by && std::abs(a[3] - b[3]) <= by;
}
bool Make(const std::string& own, PictureSize within, Is what, bool jpeg, SmallPicture& out, size_t most = KytyLink::MOST_ART_BYTES) {
	g_why = "?"; // (what was said of the one before does not count)
	return MakeSmall(From(own), within, what, jpeg, most, out, g_why);
}
long MemoryKb(const char* what) {
	std::ifstream in("/proc/self/status");
	for (std::string line; std::getline(in, line);) {
		if (line.starts_with(what)) {
			return std::strtol(line.c_str() + std::strlen(what), nullptr, 10);
		}
	}
	return 0;
}

void Pictures() {
	CHECK((Inside({512, 512}, {256, 256}) == PictureSize {256, 256}) && (Inside({3840, 2160}, {1280, 720}) == PictureSize {1280, 720}) && (Inside({100, 50}, {256, 256}) == PictureSize {100, 50}));
	CHECK((Inside({3000, 2160}, {1280, 720}) == PictureSize {1000, 720}) && (Inside({3840, 1}, {1280, 720}) == PictureSize {1280, 1}) && (Inside({1, 2160}, {1280, 720}) == PictureSize {1, 720}));
	const auto large = Png(3840, 2160, 4, [](int x, int y) { return Quarters(x, y, 3840, 2160); });
	SmallPicture small;
	{ // the largest that there may be, without a bit more memory than was said
		(void)malloc_trim(0);
		std::ofstream("/proc/self/clear_refs") << 5; // (the peak begins anew)
		const long before = MemoryKb("VmRSS:");
		CHECK(Make(large, {1920, 1080}, Is::Picture, false, small) && !small.jpeg && (small.size == PictureSize {1920, 1080}));
		const long after = MemoryKb("VmHWM:");
		std::printf("a picture of 3840x2160 took %ld MB\n", (after - before) / 1024);
		CHECK(after - before > 30 * 1024 && after - before < 110 * 1024);
	}
	auto seen = Look(small.bytes);
	CHECK(seen.width == 1920 && seen.height == 1080 && seen.channels == 3); // (nothing in it is clear)
	CHECK(Near(seen.At(10, 10), {255, 0, 0, 255}, 0) && Near(seen.At(1900, 10), {0, 255, 0, 255}, 0) && Near(seen.At(10, 1070), {0, 0, 255, 255}, 0) && Near(seen.At(1900, 1070), {255, 255, 255, 255}, 0));
	CHECK(Make(large, {1280, 720}, Is::Picture, true, small) && small.jpeg && Near(Look(small.bytes).At(10, 10), {255, 0, 0, 255}, 6));
	CHECK(Make(large, {1280, 720}, Is::Picture, false, small, 3000) && small.bytes.size() <= 3000 && small.size.width < 1280); // smaller still, until it fits
	for (const auto& [width, height]: {std::pair(3841, 100), std::pair(100, 2161)}) {
		CHECK(!Make(Png(width, height, 3, [](int, int) { return std::array<uint8_t, 4> {1, 2, 3, 4}; }), {256, 256}, Is::Picture, false, small));
	}
	auto deep = Png(64, 64, 3, [](int, int) { return std::array<uint8_t, 4> {9, 9, 9, 9}; });
	CHECK(Make(deep, {256, 256}, Is::Picture, false, small) && (small.size == PictureSize {64, 64})); // never larger
	deep[24] = 16;
	CHECK(!Make(deep, {256, 256}, Is::Picture, false, small)); // of 16 bits for each colour
	const auto icon = Png(512, 512, 4, [](int x, int y) { return Quarters(x, y, 512, 512); });
	for (const size_t size: {size_t {0}, size_t {10}, size_t {33}, size_t {60}, icon.size() / 2, icon.size() - 20}) { // cut off
		CHECK(!Make(icon.substr(0, size), {256, 256}, Is::Picture, false, small));
	}
	CHECK(!Make(std::string(100000, 'x'), {256, 256}, Is::Picture, false, small));
	auto lies = icon; // says that it is one pixel, and has more in it
	lies[16] = lies[17] = lies[18] = lies[20] = lies[21] = lies[22] = 0;
	lies[19] = lies[23] = 1;
	(void)Make(lies, {256, 256}, Is::Picture, false, small); // (whatever it is, nothing breaks)
	for (size_t i = 33; i < icon.size(); i += 97) {
		auto broken = icon;
		broken[i]   = static_cast<char>(broken[i] ^ 0x5a);
		(void)Make(broken, {256, 256}, Is::Picture, false, small);
	}

	// What is clear counts for no colour, and stays clear.
	const auto half = Png(200, 200, 4, [](int x, int) { return x % 2 != 0 ? std::array<uint8_t, 4> {200, 100, 50, 255} : std::array<uint8_t, 4> {0, 0, 0, 0}; });
	CHECK(Make(half, {100, 100}, Is::Picture, true, small) && !small.jpeg);
	seen = Look(small.bytes);
	CHECK(seen.channels == 4 && Near(seen.At(50, 50), {200, 100, 50, 128}, 1));

	// A layer stays whole, whatever is in it: the app needs to know where. Only one in which nothing can be seen is none, and that is no fault of the file.
	const auto over = [](int left, int top, int right, int bottom, uint8_t alpha = 255) {
        return Png(1920, 1080, 4, [=](int x, int y) { return x >= left && x < right && y >= top && y < bottom ? std::array<uint8_t, 4> {250, 250, 250, alpha} : std::array<uint8_t, 4> {0, 0, 0, 0}; });
	};
	CHECK(Make(over(300, 750, 900, 900), {1280, 720}, Is::Layer, true, small) && (small.size == PictureSize {1280, 720}) && !small.jpeg);
	seen = Look(small.bytes);
	CHECK(Near(seen.At(201, 501), {250, 250, 250, 255}, 0) && Near(seen.At(599, 599), {250, 250, 250, 255}, 0) && seen.At(198, 501)[3] == 0 && seen.At(601, 599)[3] == 0 && seen.At(599, 601)[3] == 0);
	CHECK(Make(over(100, 0, 1600, 1080), {1280, 720}, Is::Layer, true, small) && (small.size == PictureSize {1280, 720}));
	CHECK(!Make(over(0, 0, 0, 0), {1280, 720}, Is::Layer, true, small) && g_why.empty() && !Make(over(0, 0, 1920, 1080, 16), {1280, 720}, Is::Layer, true, small) && g_why.empty());
	CHECK(Make(over(0, 0, 0, 0), {1280, 720}, Is::Picture, true, small)); // (another picture is what it is)
	CHECK(Make(over(0, 0, 1920, 1080, 254), {1280, 720}, Is::Layer, true, small) && small.jpeg && Make(over(0, 0, 1920, 1080, 253), {1280, 720}, Is::Layer, true, small) && !small.jpeg);
	uint32_t   random = 1;
	const auto noise  = Png(640, 360, 4, [&](int, int) {
        random = random * 1664525 + 1013904223;
        return std::array<uint8_t, 4> {static_cast<uint8_t>(random >> 24u), static_cast<uint8_t>(random >> 16u), static_cast<uint8_t>(random >> 8u), static_cast<uint8_t>(random >> 25u)};
	});
	CHECK(Make(noise, {1280, 720}, Is::Layer, true, small, 100000) && small.bytes.size() <= 100000 && small.size.width >= 100 && small.size.width < 640); // too many bytes: smaller, and not none
}

// ---- BC7

// `parts`: how much and in how many bits, from the block's lowest bit on; the rest is 0.
std::array<uint8_t, BC7_BLOCK_BYTES> Block(std::initializer_list<std::pair<uint32_t, uint32_t>> parts) {
	std::array<uint8_t, BC7_BLOCK_BYTES> block {};
	uint32_t                             at = 0;
	for (const auto& [value, bits]: parts) {
		for (uint32_t i = 0; i < bits; i++, at++) {
			block[at / 8] = static_cast<uint8_t>(block[at / 8] | (value >> i & 1u) << at % 8);
		}
	}
	CHECK(at <= 128);
	return block;
}
using Pixel = std::array<int, 4>;
Pixel At(const std::array<uint8_t, BC7_BLOCK_BYTES>& block, size_t pixel) {
	std::array<uint8_t, 64> pixels;
	UnpackBc7(block, pixels.data(), 16);
	return {pixels[pixel * 4], pixels[pixel * 4 + 1], pixels[pixel * 4 + 2], pixels[pixel * 4 + 3]};
}

void Blocks() {
	{ // mode 0: three pairs, of 4 bits and a lowest one for each colour. In partition 0 the pixels belong to pairs 0011 0011 0221 2222
		const auto b = Block({{1, 1}, {0, 4}, {15, 4}, {15, 4}, {0, 16}, {0, 8}, {15, 4}, {15, 4}, {0, 8}, {0, 16}, {15, 4}, {15, 4}, {0b111111, 6}});
		CHECK((At(b, 0) == Pixel {255, 8, 8, 255}) && (At(b, 3) == Pixel {8, 255, 8, 255}) && (At(b, 9) == Pixel {8, 8, 255, 255}) && (At(b, 11) == Pixel {8, 255, 8, 255}) && (At(b, 15) == Pixel {8, 8, 255, 255}));
	}
	{ // mode 1: two pairs, of 6 bits and a lowest one that both ends share; 0011 in each row. The first index has 2 bits, the others 3
		const auto b = Block({{2, 2}, {0, 6}, {0, 6}, {63, 6}, {63, 6}, {63, 6}, {0, 24}, {0, 24}, {0b10, 2}, {0, 2}, {7, 3}, {0, 3}, {0, 3}, {3, 3}});
		CHECK((At(b, 0) == Pixel {0, 0, 0, 255}) && (At(b, 1) == Pixel {253, 0, 0, 255}) && (At(b, 2) == Pixel {255, 2, 2, 255}) && (At(b, 4) == Pixel {(253 * 27 + 32) / 64, 0, 0, 255}));
	}
	{ // mode 2: three pairs of 5 bits. The first of pair 1 and of pair 2 have a bit less too: pixels 3 and 15
		const auto b = Block({{4, 3}, {0, 6}, {0, 5}, {31, 5}, {0, 5}, {31, 5}, {0, 5}, {31, 5}, {0, 30}, {0, 30}, {1, 1}, {3, 2}, {3, 2}, {1, 1}, {1, 2}, {0, 18}, {1, 2}, {1, 1}});
		CHECK(At(b, 0)[0] == (255 * 21 + 32) / 64 && At(b, 1)[0] == 255 && At(b, 2)[0] == 255 && At(b, 3)[0] == (255 * 21 + 32) / 64 && At(b, 4)[0] == (255 * 21 + 32) / 64 && At(b, 13)[0] == 0);
		CHECK(At(b, 14)[0] == (255 * 21 + 32) / 64 && At(b, 15)[0] == (255 * 21 + 32) / 64);
	}
	{ // mode 3: two pairs, of 7 bits and a lowest one for each colour
		const auto b = Block({{8, 4}, {0, 6}, {100, 7}, {0, 7}, {50, 7}, {0, 7}, {0, 28}, {0, 28}, {0b0101, 4}});
		CHECK((At(b, 0) == Pixel {201, 1, 1, 255}) && (At(b, 2) == Pixel {101, 1, 1, 255}));
	}
	for (const uint32_t selector: {0u, 1u}) { // mode 4: alpha has indices of its own, of 3 bits, and the colours 2; or the other way round. 5 and 6 bits
		const auto b = Block({{16, 5}, {0, 2}, {selector, 1}, {0, 5}, {31, 5}, {0, 20}, {0, 6}, {63, 6}, {0, 1}, {1, 2}, {0, 28}, {0, 2}, {1, 3}});
		CHECK((At(b, 1) == (selector == 0 ? Pixel {(255 * 21 + 32) / 64, 0, 0, (255 * 9 + 32) / 64} : Pixel {(255 * 9 + 32) / 64, 0, 0, (255 * 21 + 32) / 64})));
	}
	constexpr std::array<Pixel, 4> TURNED {{{255, 129, 0, 77}, {77, 129, 0, 255}, {255, 77, 0, 129}, {255, 129, 77, 0}}};
	for (uint32_t rotation = 0; rotation < 4; rotation++) { // mode 5: 7 bits and 8, and alpha may have changed places with a colour
		CHECK(At(Block({{32, 6}, {rotation, 2}, {127, 7}, {0, 7}, {64, 7}, {0, 7}, {0, 14}, {77, 8}}), 0) == TURNED[rotation]);
	}
	{ // mode 6: one pair, 7 bits and a lowest one for each colour, indices of 4
		const auto b = Block({{64, 7}, {0, 7}, {127, 7}, {127, 7}, {127, 7}, {0, 14}, {0, 7}, {127, 7}, {0b10, 2}, {0, 3}, {15, 4}, {8, 4}});
		CHECK((At(b, 0) == Pixel {0, 254, 0, 0}) && (At(b, 1) == Pixel {255, 255, 1, 255}) && (At(b, 2) == Pixel {(255 * 34 + 32) / 64, (254 * 30 + 255 * 34 + 32) / 64, (34 + 32) / 64, (255 * 34 + 32) / 64}));
	}
	{ // mode 7: two pairs, of 5 bits and a lowest one for all four
		const auto b = Block({{128, 8}, {0, 6}, {31, 5}, {0, 15}, {0, 20}, {0, 20}, {16, 5}, {0, 15}, {0b0001, 4}});
		CHECK((At(b, 0) == Pixel {255, 4, 4, 134}) && (At(b, 2) == Pixel {0, 0, 0, 0}));
	}
	CHECK((At(Block({{0, 8}, {0xffffffff, 32}, {0xffffffff, 32}, {0xffffffff, 32}, {0xffffff, 24}}), 5) == Pixel {0, 0, 0, 0})); // no mode

	// 4,096 blocks of each mode from a row of numbers, so that each partition comes with all that there is in a block: a sum (FNV-1a) over the pixels that another decoder, Pillow 13.0.0, made of them.
	constexpr std::array<uint64_t, 8> SUMS {
	    0x9c5c712f342511c2ull, 0xfe0f199c4093c5ffull, 0xd620fbcb13d038d6ull, 0xb6ceef555991a386ull, 0xa03d8ec6276a1886ull, 0x216f38659ad72431ull, 0x0cdeeb1d72c98ffbull, 0x37f73404ec0d41e3ull,
	};
	for (uint32_t mode = 0; mode < SUMS.size(); mode++) {
		uint64_t   row = mode + 1, sum = 0xcbf29ce484222325ull;
		const auto next = [&row] { return row = row * 6364136223846793005ull + 1442695040888963407ull; };
		for (int i = 0; i < 4096; i++) {
			std::array<uint8_t, BC7_BLOCK_BYTES> block;
			for (size_t half = 0; half < 2; half++) {
				uint64_t number = next();
				number ^= next() >> 32u;
				for (size_t b = 0; b < 8; b++) {
					block[half * 8 + b] = static_cast<uint8_t>(number >> 8 * b);
				}
			}
			block[0] = static_cast<uint8_t>((block[0] & ~((2u << mode) - 1)) | 1u << mode);
			std::array<uint8_t, 64> pixels;
			UnpackBc7(block, pixels.data(), 16);
			for (const uint8_t byte: pixels) {
				sum = (sum ^ byte) * 0x100000001b3ull;
			}
		}
		CHECK(sum == SUMS[mode]);
	}
	std::array<uint8_t, 4 * 40> wide; // the rows lie where they are asked for, and nothing between them is touched
	wide.fill(9);
	UnpackBc7(Block({{0, 8}}), wide.data(), 40);
	for (size_t i = 0; i < wide.size(); i++) {
		CHECK(wide[i] == (i % 40 < 16 ? 0 : 9));
	}
}

// One of `width` x `height` pixels; `block`: that of so many blocks across and down.
std::string Dds(uint32_t width, uint32_t height, const std::function<std::array<uint8_t, BC7_BLOCK_BYTES>(uint32_t, uint32_t)>& block) {
	std::array<uint32_t, 37> head {};
	head[0]  = 0x20534444;
	head[1]  = 124;
	head[3]  = height;
	head[4]  = width;
	head[7]  = 1;
	head[19] = 32;
	head[20] = 4;
	head[21] = 0x30315844;
	head[32] = 98;
	head[33] = 3;
	head[35] = 1;
	std::string dds(reinterpret_cast<const char*>(head.data()), sizeof(head));
	for (uint32_t y = 0; y < (height + 3) / 4; y++) {
		for (uint32_t x = 0; x < (width + 3) / 4; x++) {
			const auto one = block(x, y);
			dds.append(reinterpret_cast<const char*>(one.data()), one.size());
		}
	}
	return dds;
}
// One colour, and what is 0 or 255 of it is so exactly (mode 5).
std::array<uint8_t, BC7_BLOCK_BYTES> Plain(const std::array<uint8_t, 4>& c) {
	const auto r = uint32_t {c[0]} >> 1u, g = uint32_t {c[1]} >> 1u, b = uint32_t {c[2]} >> 1u;
	return Block({{32, 6}, {0, 2}, {r, 7}, {r, 7}, {g, 7}, {g, 7}, {b, 7}, {b, 7}, {c[3], 8}, {c[3], 8}});
}

void DdsPictures() {
	SmallPicture small;
	const auto   large = Dds(3840, 2160, [](uint32_t x, uint32_t y) { return Plain(Quarters(static_cast<int>(x), static_cast<int>(y), 960, 540)); });
	{ // never whole in the memory
		(void)malloc_trim(0);
		std::ofstream("/proc/self/clear_refs") << 5; // (the peak begins anew)
		const long before = MemoryKb("VmRSS:");
		const auto since  = NowUs();
		CHECK(Make(large, {1920, 1080}, Is::Picture, false, small) && !small.jpeg && (small.size == PictureSize {1920, 1080}));
		const auto us    = NowUs() - since;
		const long after = MemoryKb("VmHWM:");
		std::printf("a DDS of 3840x2160 took %ld MB and %d ms\n", (after - before) / 1024, static_cast<int>(us / 1000));
		CHECK(after - before > 8 * 1024 && after - before < 32 * 1024);
	}
	auto seen = Look(small.bytes);
	CHECK(seen.width == 1920 && seen.height == 1080 && seen.channels == 3);
	CHECK(Near(seen.At(10, 10), {255, 0, 0, 255}, 0) && Near(seen.At(1900, 10), {0, 255, 0, 255}, 0) && Near(seen.At(10, 1070), {0, 0, 255, 255}, 0) && Near(seen.At(1900, 1070), {255, 255, 255, 255}, 0));
	CHECK(Near(seen.At(959, 539), {255, 0, 0, 255}, 0) && Near(seen.At(960, 540), {255, 255, 255, 255}, 0)); // (each block in its place)
	CHECK(Make(large, {1280, 720}, Is::Picture, true, small) && small.jpeg);

	// Sides that are no whole blocks, and a layer.
	const auto odd = Dds(10, 6, [](uint32_t x, uint32_t y) { return Plain(x == 2 && y == 1 ? std::array<uint8_t, 4> {255, 0, 0, 255} : std::array<uint8_t, 4> {0, 0, 0, 0}); });
	CHECK(odd.size() == 148 + 6 * 16 && Make(odd, {256, 256}, Is::Layer, true, small) && (small.size == PictureSize {10, 6}));
	seen = Look(small.bytes);
	CHECK((seen.At(8, 4) == Pixel {255, 0, 0, 255}) && (seen.At(9, 5) == Pixel {255, 0, 0, 255}) && seen.At(7, 5)[3] == 0 && seen.At(9, 3)[3] == 0);
	const auto clear = Dds(64, 64, [](uint32_t, uint32_t) { return Plain({255, 255, 255, 0}); });
	CHECK(!Make(clear, {256, 256}, Is::Layer, true, small) && g_why.empty());

	// What it says of itself counts, and only what is known here is taken.
	const auto with = [&](std::initializer_list<std::pair<size_t, uint32_t>> numbers) {
		auto file = clear;
		for (const auto& [at, number]: numbers) {
			std::memcpy(&file[at * 4], &number, 4);
		}
		return file;
	};
	const auto none = [&](const std::string& file, const char* why) { return !Make(file, {256, 256}, Is::Picture, true, small) && g_why.find(why) != std::string::npos; };
	CHECK(Make(with({}), {256, 256}, Is::Picture, true, small) && g_why.empty() && Make(with({{32, 99}}), {256, 256}, Is::Picture, true, small) && Make(with({{7, 0}, {6, 1}, {36, 1}}), {256, 256}, Is::Picture, true, small));
	CHECK(none(with({{32, 71}}), "format 71") && none(with({{32, 97}}), "format 97") && none(with({{21, 0x31545844}}), "DX10") && none(with({{20, 0}}), "DX10") && none(with({{1, 125}}), "DX10") && none(with({{19, 0}}), "DX10"));
	for (const auto& [at, number]: {std::pair<size_t, uint32_t>(33, 4), {33, 2}, {6, 2}, {7, 2}, {28, 0xfe00}, {28, 0x200000}, {34, 4}, {35, 0}, {35, 6}}) {
		CHECK(none(with({{at, number}}), "one flat picture"));
	}
	CHECK(none(with({{36, 2}}), "alpha") && none(with({{36, 4}}), "alpha"));
	for (const auto& [width, height]: {std::pair(0u, 64u), std::pair(64u, 0u), std::pair(3841u, 64u), std::pair(64u, 2161u), std::pair(0xffffffffu, 0xffffffffu), std::pair(0x40000000u, 4u), std::pair(0xfffffffdu, 0xfffffffdu)}) {
		CHECK(none(with({{4, width}, {3, height}}), "a picture of "));
	}
	for (const auto& [width, height]: {std::pair(3840u, 2160u), std::pair(68u, 64u), std::pair(60u, 64u), std::pair(1u, 1u), std::pair(64u, 65u)}) { // more or less than there is
		CHECK(none(with({{4, width}, {3, height}}), "another length"));
	}
	CHECK(Make(with({{4, 61}, {3, 63}}), {256, 256}, Is::Picture, true, small) && (small.size == PictureSize {61, 63})); // (as many blocks)
	CHECK(none(clear + "x", "another length"));
	for (const size_t size: {size_t {0}, size_t {3}}) {
		CHECK(none(clear.substr(0, size), "neither"));
	}
	for (const size_t size: {size_t {4}, size_t {33}, size_t {34}, size_t {128}, size_t {147}}) {
		CHECK(none(clear.substr(0, size), "DX10"));
	}
	for (const size_t size: {size_t {148}, size_t {149}, clear.size() / 2, clear.size() - 1}) {
		CHECK(none(clear.substr(0, size), "another length"));
	}
	uint32_t   random = 7;
	const auto any    = Dds(128, 128, [&](uint32_t, uint32_t) { // whatever is in the blocks is a picture
        std::array<uint8_t, BC7_BLOCK_BYTES> block;
        for (auto& byte: block) {
            random = random * 1664525 + 1013904223;
            byte   = static_cast<uint8_t>(random >> 24u);
        }
        return block;
	});
	CHECK(Make(any, {100, 100}, Is::Picture, true, small) && (small.size == PictureSize {100, 100}));
	for (size_t i = 0; i < 148; i++) { // and nothing that its head says breaks anything
		for (const int bits: {0x01, 0x80, 0xff}) {
			auto broken = any;
			broken[i]   = static_cast<char>(broken[i] ^ bits);
			(void)Make(broken, {100, 100}, Is::Picture, true, small);
		}
	}
}

void Art() {
	const Folder      folder("art");
	const auto        icon = [](int size, uint8_t red) { return Png(size, size, 3, [=](int, int) { return std::array<uint8_t, 4> {red, 0, 0, 255}; }); };
	const fs::path    game = folder.at / "games" / "one's \"game\"", cache = folder.at / "cache";
	TitleArt          art(cache);
	std::string       why;
	ListedTitle       title {.id = Id("MADE00001"), .path = game};
	const auto        count = [&] { return fs::exists(cache) ? std::distance(fs::directory_iterator(cache), {}) : 0; };
	const auto        red   = [](const KytyLink::TitlesHere::ArtCopy& copy) {
        const auto text = TextIn(copy.file);
        return Look({reinterpret_cast<const uint8_t*>(text.data()), text.size()}).At(3, 3)[0];
	};
	Put(game / "sce_sys/icon0.png", icon(512, 10));
	auto stamps = art.Stamps(title);
	CHECK(stamps[0] != 0 && stamps[1] == 0 && stamps[2] == 0 && art.Stamps(title) == stamps);
	KytyLink::TitlesHere::ArtCopy copy;
	CHECK(art.Get(title, ArtKind::Background, ArtSize::Small, false, false, copy, why) == ArtLack::NoArt && art.Get(title, ArtKind {9}, ArtSize::Small, false, false, copy, why) == ArtLack::NoArt);
	CHECK(art.Get(title, ArtKind::Icon, ArtSize::Small, false, true, copy, why) == ArtLack::ArtLater && count() == 0); // a title runs
	CHECK(art.Get(title, ArtKind::Icon, ArtSize::Small, false, false, copy, why) == ArtLack::Comes && copy.width == 256 && copy.height == 256 && copy.stamp == stamps[0] && red(copy) == 10 && count() == 1);
	const auto first = copy.file;
	CHECK(art.Get(title, ArtKind::Icon, ArtSize::Small, true, true, copy, why) == ArtLack::Comes && copy.file == first && copy.coding == KytyLink::ArtCoding::Png); // kept
	CHECK(art.Get(title, ArtKind::Icon, ArtSize::Large, true, false, copy, why) == ArtLack::Comes && copy.width == 512 && copy.coding == KytyLink::ArtCoding::Jpeg && count() == 2);
	CHECK(art.Get(title, ArtKind::Icon, ArtSize::Large, false, false, copy, why) == ArtLack::Comes && copy.coding == KytyLink::ArtCoding::Png && count() == 3); // for one that cannot unpack that

	// Another picture: another stamp, and the copies of the one before go.
	Put(game / "sce_sys/icon0.png", icon(300, 77));
	CHECK(art.Stamps(title)[0] != stamps[0] && art.Get(title, ArtKind::Icon, ArtSize::Small, false, false, copy, why) == ArtLack::Comes && red(copy) == 77 && !fs::exists(first) && count() == 3);
	// What lies over the title's files goes before them.
	stamps = art.Stamps(title);
	Put(folder.at / "games/MADE00001.overlay/sce_sys/icon0.png", icon(300, 99));
	CHECK(art.Stamps(title)[0] != stamps[0] && art.Get(title, ArtKind::Icon, ArtSize::Small, false, false, copy, why) == ArtLack::Comes && red(copy) == 99);
	fs::remove_all(folder.at / "games/MADE00001.overlay");
	CHECK(art.Stamps(title) == stamps);

	// One that is of no use is looked at once.
	Put(game / "sce_sys/pic0.png", "no picture");
	CHECK(art.Stamps(title)[1] != 0 && art.Get(title, ArtKind::Background, ArtSize::Small, false, false, copy, why) == ArtLack::NoArt);
	CHECK(art.Get(title, ArtKind::Background, ArtSize::Small, false, true, copy, why) == ArtLack::NoArt); // (known, or it would be ArtLater)

	// Out of an archive, whole and once more.
	fs::remove(game / "sce_sys/pic0.png");
	Put(game / "eboot.bin", std::string(100000, 'e'));
	const fs::path packed = folder.at / "games/packed.zar";
	CHECK(Common::PackArchive(game, packed, [](uint64_t, uint64_t) { return true; }));
	ListedTitle in {.id = Id("MADE00002"), .path = packed};
	CHECK(art.Stamps(in)[0] != 0 && art.Stamps(in)[1] == 0 && art.Get(in, ArtKind::Icon, ArtSize::Small, false, false, copy, why) == ArtLack::Comes && red(copy) == 77);

	// No more than there is room for: what was not asked for longest goes.
	const auto kept = fs::file_size(copy.file);
	TitleArt   tight(cache, kept * 2);
	const auto old = copy.file;
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	Put(game / "sce_sys/icon0.png", icon(300, 111));
	CHECK(tight.Get(title, ArtKind::Icon, ArtSize::Small, false, false, copy, why) == ArtLack::Comes && fs::exists(copy.file) && fs::exists(old));
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	CHECK(tight.Get(in, ArtKind::Icon, ArtSize::Small, false, false, copy, why) == ArtLack::Comes); // (asked for: now it is the newer one)
	std::this_thread::sleep_for(std::chrono::milliseconds(20));
	Put(folder.at / "games/three/sce_sys/icon0.png", icon(300, 5));
	CHECK(tight.Get({.id = Id("MADE00003"), .path = folder.at / "games/three"}, ArtKind::Icon, ArtSize::Small, false, false, copy, why) == ArtLack::Comes && fs::exists(old) && count() <= 2);

	// It cannot be written: later.
	why.clear();
	fs::remove_all(cache);
	Put(cache, "a file in the folder's place");
	CHECK(art.Get(title, ArtKind::Icon, ArtSize::Small, false, false, copy, why) == ArtLack::ArtLater && !why.empty());
}

// Each of them may be a DDS.
void DdsArt() {
	const Folder   folder("dds");
	const auto     png = [](uint8_t red) { return Png(64, 64, 3, [=](int, int) { return std::array<uint8_t, 4> {red, 0, 0, 255}; }); };
	const auto     dds = [](uint8_t blue) { return Dds(64, 64, [=](uint32_t, uint32_t) { return Plain({0, 0, blue, 255}); }); };
	const fs::path game = folder.at / "games/one", cache = folder.at / "cache", sys = game / "sce_sys";
	TitleArt       art(cache);
	std::string    why;
	ListedTitle    title {.id = Id("MADE00001"), .path = game};
	const auto     is_dds = [](const KytyLink::TitlesHere::ArtCopy& copy) { // by its colour
        const auto text = TextIn(copy.file);
        const auto at   = Look({reinterpret_cast<const uint8_t*>(text.data()), text.size()}).At(3, 3);
        CHECK((at[0] > 200) != (at[2] > 200));
        return at[2] > 200;
	};
	KytyLink::TitlesHere::ArtCopy copy;
	const auto comes = [&](TitleArt& by, const ListedTitle& of, ArtKind kind) { return by.Get(of, kind, ArtSize::Small, false, false, copy, why) == ArtLack::Comes && copy.stamp == by.Stamps(of)[static_cast<size_t>(kind) - 1]; };

	for (size_t i = 0; i < KytyLink::ART_KINDS; i++) { // every kind, alone and then beside a PNG, which goes before it
		const std::string name = std::array {"icon0", "pic0", "pic2", "pic1"}[i];
		const auto        kind = static_cast<ArtKind>(i + 1);
		Put(sys / (name + ".dds"), dds(255));
		const auto only = art.Stamps(title);
		CHECK(only[i] != 0 && art.Get(title, kind, ArtSize::Small, false, true, copy, why) == ArtLack::ArtLater && comes(art, title, kind) && is_dds(copy) && why.empty());
		CHECK(std::count(only.begin(), only.end(), uint64_t {0}) == static_cast<long>(KytyLink::ART_KINDS - 1));
		Put(sys / (name + ".png"), png(255));
		CHECK(art.Stamps(title)[i] != only[i] && comes(art, title, kind) && !is_dds(copy));
		fs::remove(sys / (name + ".png"));
		CHECK(art.Stamps(title) == only && comes(art, title, kind) && is_dds(copy));
		fs::remove(sys / (name + ".dds"));
	}

	// Two names of one file are two pictures: as a PNG it is looked at first, whatever is in it.
	Put(sys / "pic0.dds", dds(255));
	const auto as_dds = art.Stamps(title)[1];
	fs::create_hard_link(sys / "pic0.dds", sys / "pic0.png");
	CHECK(art.Stamps(title)[1] != as_dds);
	fs::remove(sys / "pic0.png");

	// What lies over the title's files is among them: its DDS goes before the title's, and not before the title's PNG.
	const fs::path over = folder.at / "games/MADE00001.overlay/sce_sys";
	const auto     own  = art.Stamps(title)[1];
	Put(over / "pic0.dds", dds(255));
	const auto from_over = art.Stamps(title)[1];
	CHECK(from_over != own && comes(art, title, ArtKind::Background) && is_dds(copy));
	Put(sys / "pic0.png", png(255));
	CHECK(comes(art, title, ArtKind::Background) && !is_dds(copy));
	fs::remove(sys / "pic0.png");
	fs::remove(over / "pic0.dds");
	Put(over / "pic0.png", png(255));
	CHECK(comes(art, title, ArtKind::Background) && !is_dds(copy));
	fs::remove_all(folder.at / "games/MADE00001.overlay");
	CHECK(art.Stamps(title)[1] == own);

	// Kept from before a layer was sent whole (the stamp was the file's mark and the kind): that there is none, and a piece that was cut out. Neither is taken for what is there now.
	Put(sys / "pic2.png", png(255));
	std::array<char, 17> digits {};
	(void)std::snprintf(digits.data(), digits.size(), "%016llx", static_cast<unsigned long long>(Mixed(MarkOfFile(sys / "pic2.png"), 3) | 1u));
	for (const char* rest: {"none", "20x10.png"}) {
		const auto before = cache / (std::string("MADE00001.3.s.") + digits.data() + "." + rest);
		Put(before, rest[0] == 'n' ? "" : png(9));
		CHECK(comes(art, title, ArtKind::Logo) && copy.width == 64 && !is_dds(copy));
		fs::remove(copy.file);
		CHECK(comes(art, title, ArtKind::Logo) && copy.width == 64 && !fs::exists(before));
	}
	fs::remove(sys / "pic2.png");

	// Out of an archive, whose files all have its mark: which of them it is has to be in the stamp.
	Put(sys / "icon0.dds", dds(255));
	Put(game / "eboot.bin", std::string(100000, 'e'));
	const auto pack = [&](const char* name) {
		ListedTitle in {.id = Id("MADE00002"), .path = folder.at / "games" / name};
		CHECK(Common::PackArchive(game, in.path, [](uint64_t, uint64_t) { return true; }));
		return in;
	};
	const auto   in     = pack("packed.zar");
	const auto   stamps = art.Stamps(in);
	CHECK(comes(art, in, ArtKind::Icon) && is_dds(copy) && comes(art, in, ArtKind::Background) && is_dds(copy) && stamps[2] == 0);
	CHECK(stamps[0] != (Mixed(MarkOfFile(in.path), 1) | 1u)); // (as the archive's PNG would have)

	// One that is of no use is looked at once, and why is said once.
	auto broken = dds(255);
	broken.resize(broken.size() - 1);
	Put(sys / "pic2.dds", broken);
	CHECK(art.Get(title, ArtKind::Logo, ArtSize::Small, false, false, copy, why) == ArtLack::NoArt && why.find("pic2.dds is not shown: ") != std::string::npos);
	why.clear();
	CHECK(art.Get(title, ArtKind::Logo, ArtSize::Small, false, true, copy, why) == ArtLack::NoArt && why.empty());
	Put(sys / "pic2.dds", Dds(64, 64, [](uint32_t, uint32_t) { return Plain({9, 9, 9, 0}); })); // nothing to see: nothing to say
	CHECK(art.Get(title, ArtKind::Logo, ArtSize::Small, false, false, copy, why) == ArtLack::NoArt && why.empty());
	Put(sys / "pic2.dds", dds(255));
	CHECK(comes(art, title, ArtKind::Logo) && is_dds(copy)); // and one that is mended is there

	// What lies under the layer while the title starts is as the background: also as JPEG, and the same whatever comes of the layer.
	Put(sys / "pic1.dds", Dds(3840, 2160, [](uint32_t, uint32_t) { return Plain({0, 0, 255, 255}); }));
	CHECK(art.Get(title, ArtKind::Start, ArtSize::Large, true, false, copy, why) == ArtLack::Comes && copy.coding == KytyLink::ArtCoding::Jpeg && copy.width == 1920 && copy.height == 1080 && is_dds(copy));
	CHECK(art.Get(title, ArtKind::Start, ArtSize::Small, true, false, copy, why) == ArtLack::Comes && copy.width == 1280 && copy.height == 720);
}

// kyty_emulator --zar-cat <dir|zar> <file> <w>x<h>
void OneForThePlugin() {
	const Folder   folder("plugin");
	const fs::path game = folder.at / "games/one", packed = folder.at / "games/one.zar", over = folder.at / "games/MADE00001.overlay/sce_sys/pic2.dds";
	const auto     dds = [](uint8_t blue, uint8_t alpha) { return Dds(640, 360, [=](uint32_t x, uint32_t) { return Plain({0, 0, blue, x < 80 ? alpha : uint8_t {255}}); }); };
	std::string    text; // what came out
	const auto     cat = [&](const fs::path& of, const char* file, const char* size) {
		char*       at    = nullptr;
		size_t      bytes = 0;
		std::FILE*  out   = open_memstream(&at, &bytes);
		const int   ended = WriteGamePicture(of, file, size, out);
		std::fclose(out);
		text.assign(at, bytes);
		std::free(at);
		return ended;
	};
	const auto seen = [&] { return Look({reinterpret_cast<const uint8_t*>(text.data()), text.size()}); };
	Put(game / "sce_sys/param.json", R"({"titleId": "MADE00001"})");
	Put(game / "sce_sys/pic2.dds", dds(255, 0));
	Put(game / "eboot.bin", std::string(100000, 'e'));
	CHECK(Common::PackArchive(game, packed, [](uint64_t, uint64_t) { return true; }));
	for (const auto& of: {game, packed}) {
		CHECK(cat(of, "sce_sys/pic2.dds", "320x320") == 0);
		CHECK(seen().width == 320 && seen().height == 180 && seen().channels == 4 && seen().At(5, 5)[3] == 0 && (seen().At(300, 5) == Pixel {0, 0, 255, 255})); // whole, in its own shape
		CHECK(cat(of, "sce_sys/pic2.dds", "3840x2160") == 0 && seen().width == 640); // never larger
		CHECK(cat(of, "sce_sys/pic0.dds", "320x320") == 1 && text.empty());
		for (const char* size: {"", "x", "320", "320x", "x320", "0x320", "320x0", "-1x5", "320x320x", "320x320 ", "99999999999x5"}) {
			CHECK(cat(of, "sce_sys/pic2.dds", size) == 2 && text.empty());
		}
		Put(over, dds(0, 255)); // the game would get that one
		CHECK(cat(of, "sce_sys/pic2.dds", "320x320") == 0 && (seen().At(5, 5) == Pixel {0, 0, 0, 255}));
		Put(over, dds(0, 255).substr(0, 1000));
		CHECK(cat(of, "sce_sys/pic2.dds", "320x320") == 1 && text.empty());
		fs::remove(over);
	}
	Put(game / "sce_sys/pic2.png", Png(64, 64, 3, [](int, int) { return std::array<uint8_t, 4> {255, 0, 0, 255}; }));
	CHECK(cat(game, "sce_sys/pic2.png", "32x32") == 0 && seen().width == 32 && (seen().At(3, 3) == Pixel {255, 0, 0, 255}));
	CHECK(cat(folder.at / "nowhere", "sce_sys/pic2.dds", "32x32") == 1 && text.empty());
}

// ---- Starting and ending

// This machine with a program in the place of each that the service or the run script calls. They write down their words, each between [ and ], a line for each call.
struct Machine {
	Folder   folder;
	fs::path at = folder.at, bin = at / "bin", stub = at / "stub", runtime = at / "run", share = at / "share/KytyPS5-Native", config = at / "config/KytyPS5-Native";
	fs::path game = at / "games/it's a \"game\" of $HOME & more";
	pid_t    steam = 0;

	explicit Machine(const char* name): folder(name) {
		fs::create_directories(runtime);
		fs::create_directories(at / "screens");
		fs::create_directories(at / "home/.steam");
		fs::create_directories(config);
		fs::create_directories(bin);
		Put(at / "screens/X0", "");
		fs::copy_file(LINK_SERVICE_RUN_SCRIPT, bin / "kytyps5-run.sh");
		(void)chmod((bin / "kytyps5-run.sh").c_str(), 0755);
		Put(bin / "kytyps5-decky.py", "import sys\n");
		Put(config / "kytylink", "network\n");
		Game(game, "MADE00001");
		const std::string head = "#!/bin/bash\nT='" + at.string() + "'\nsay() { local w line=$1; shift; for w in \"$@\"; do line+=\" [$w]\"; done; echo \"$line\" >> \"$T/said\"; }\n";
		// systemd: what it is to run is no child of who asks.
		Put(stub / "systemd-run", head + R"SH(say systemd-run "$@"
unit=
env=()
while [ "$1" != -- ]; do
	case $1 in
	--unit=*) unit=${1#*=} ;;
	-E) env+=("$2"); shift ;;
	-p) shift ;;
	/*) break ;;
	esac
	shift
done
[ "$1" = -- ] && shift
[ -e "$T/no-systemd" ] && exit 1
words=()
for w in "$@"; do words+=("${w//\$\$/\$}"); done
setsid env "${env[@]}" "${words[@]}" < /dev/null > /dev/null 2>&1 &
[ -z "$unit" ] || echo $! > "$T/unit-$unit"
exit 0
)SH",
		    0755);
		Put(stub / "systemctl", head + R"SH(say systemctl "$@"
last=${@: -1}
lives() { [ -f "$T/unit-$last" ] && ps -eo pgid=,stat= | awk -v g="$(cat "$T/unit-$last")" '$1 == g && $2 !~ /^Z/ {is = 1} END {exit !is}'; }
case " $* " in
*" show "*" kytylink-steam.service "*) if lives; then cat "$T/entry-is" 2>/dev/null || echo active; else echo inactive; fi ;;
*" show "*) cat "$T/steam-is" 2>/dev/null || echo inactive ;;
*" is-active "*) lives && [ "$(cat "$T/entry-is" 2>/dev/null || echo active)" = active ] ;;
*" kill "*) [ -f "$T/unit-$last" ] && kill -TERM "$(cat "$T/unit-$last")" 2>/dev/null; true ;;
*" stop "*) [ -f "$T/unit-$last" ] && kill -TERM -- -"$(cat "$T/unit-$last")" 2>/dev/null; true ;;
esac
)SH",
		    0755);
		Put(stub / "steam", head + "say steam \"$@\"\nexec \"$T/bin/kytyps5-run.sh\" \"$(cat \"$T/steam-${1##*/}\")\" --keep-steam\n", 0755);
		Put(stub / "xprop", "#!/bin/sh\n", 0755);
		Put(stub / "sleep", "#!/bin/sh\nexec /usr/bin/sleep \"${1}e-1\"\n", 0755); // the script's clock: it waits for a tenth of the time
		Put(bin / "kyty_emulator", head + R"SH(
case $1 in
--zar-cat) exit 1 ;;
--play-video) exec /usr/bin/sleep "$(cat "$T/video")" ;;
--progress-screen)
	say screen "$(sed -n 's/^text=//p' "$2")"
	exec /usr/bin/sleep 600 ;; # (much longer than COMES: it goes when it gives way, and not by itself)
esac
say emulator "$@"
echo "play_on=$KYTYPS5_PLAY_ON vr=$KYTY_VR_SETTING detached=$KYTYPS5_DETACHED series=$KYTYPS5_SERIES_STEAM_DOWN goes_on=$KYTY_KYTYLINK_GOES_ON" >> "$T/said"
echo $$ >> "$T/emulators"
[ -f "$T/hangs" ] && trap '' TERM
[ -f "$T/restarts" ] && trap 'exit 75' TERM && echo restarts >> "$T/said"
while [ ! -f "$T/ends" ]; do /usr/bin/sleep 0.05; done
status=$(cat "$T/ends")
rm -f "$T/ends"
[ -f "$T/leaves" ] && rm -f "$T/leaves" && touch "$KYTY_EXIT_MARKER" && /usr/bin/sleep 0.3
cat "$T/last-words" 2>/dev/null
exit "$status"
)SH",
		    0755);
		setenv("PATH", (stub.string() + ":" + g_path).c_str(), 1);
		setenv("HOME", (at / "home").c_str(), 1);
		setenv("XDG_CONFIG_HOME", (at / "config").c_str(), 1);
		setenv("XDG_DATA_HOME", (at / "share").c_str(), 1);
		setenv("XDG_RUNTIME_DIR", runtime.c_str(), 1);
		setenv("XDG_CACHE_HOME", (at / "cache").c_str(), 1);
		setenv("KYTYPS5_SCREEN", "1920x1080", 1);
		g_failed = [this] {
			std::printf("---- said\n%s---- running\n%s---- log\n%s\n", Said().c_str(), TextIn(share / ".running-title").c_str(), TextIn(share / "logs/MADE00001.log").c_str());
			std::fflush(stdout);
			Sweep();
		};
	}
	~Machine() {
		g_failed = [] {};
		Sweep();
	}
	[[nodiscard]] std::vector<int> Left() const { // whatever is still there: all of it has the folder in its environment
		std::vector<int> all;
		for (const auto& one: fs::directory_iterator("/proc")) {
			const int process = std::atoi(one.path().filename().c_str());
			if (process > 1 && process != getpid() && TextIn(one.path() / "environ").find(at.string()) != std::string::npos && BeganAt(process) != 0) {
				all.push_back(process);
			}
		}
		return all;
	}
	void Sweep() const {
		if (steam > 0) {
			(void)kill(steam, SIGKILL);
			(void)waitpid(steam, nullptr, 0);
		}
		for (int again = 0; again < 20; again++) {
			const auto left = Left();
			if (left.empty()) {
				break;
			}
			for (const int process: left) {
				(void)kill(process, SIGKILL);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
	}
	static void Game(const fs::path& folder, const std::string& id) {
		Put(folder / "sce_sys/param.json", "{\"titleId\": \"" + id + "\", \"contentVersion\": \"01.000.000\"}");
	}
	void SteamUp() {
		fs::copy_file("/usr/bin/sleep", at / "steam", fs::copy_options::overwrite_existing);
		steam = fork();
		if (steam == 0) {
			execl((at / "steam").c_str(), "steam", "1000", nullptr);
			std::_Exit(1);
		}
		Put(at / "home/.steam/steam.pid", std::to_string(steam) + "\n");
		CHECK(Within(COMES, [&] { return TextIn("/proc/" + std::to_string(steam) + "/comm") == "steam\n"; }));
	}
	[[nodiscard]] std::string Said() const { return TextIn(at / "said"); }
	[[nodiscard]] Places      Where() const { return {.script = bin / "kytyps5-run.sh", .share = share, .runtime = runtime, .home = at / "home", .screens = at / "screens", .steam_settles_s = 0}; }
	[[nodiscard]] int         Emulator() const { // the last one
        std::istringstream in(TextIn(at / "emulators"));
        int                process = 0;
        while (in >> process) {
        }
        return process;
	}
	[[nodiscard]] bool Runs() const { return BeganAt(Emulator()) != 0; }
	[[nodiscard]] bool ScriptIs(const char* state) const {
		const auto text = TextIn(share / ".running-title");
		const auto pid  = text.find("pid=");
		return text.find(std::string("state=") + state) != std::string::npos && pid != std::string::npos && BeganAt(std::atoi(text.c_str() + pid + 4)) != 0;
	}
	[[nodiscard]] bool IsPutAway() const { return !ScriptIs("runs") && !ScriptIs("ended"); }
	[[nodiscard]] bool IsEmpty() const { return Left().empty() && IsPutAway(); } // (one that is about to end has no environment any more, and is still the script that runs)
	static std::string g_path;
};
std::string Machine::g_path;

RunAnswer Start(TitleRun& run, const ListedTitle& title, PlayOn on = PlayOn::AsSet) {
	KytyLink::LibraryText text;
	return run.Start(title, on, {}, text);
}
std::optional<KytyLink::TitlesHere::Ended> EndedSoon(TitleRun& run, const char* id) { // (the real script puts its things away first)
	std::optional<KytyLink::TitlesHere::Ended> how;
	(void)Within(COMES, [&] { return (how = run.HasEnded(Id(id), NowUs())).has_value(); });
	return how;
}

void WithoutSteam() {
	Machine           m("alone");
	TitleRun          run(m.Where());
	const ListedTitle title {.id = Id("MADE00001"), .path = m.game, .options = {"--console-language=4", "--addcont-dir=/a b$PATH"}};
	CHECK(Start(run, title, PlayOn::InHeadset) == RunAnswer::Accepted && Within(COMES, [&] { return m.Runs() && m.ScriptIs("runs"); }));
	auto said = m.Said();
	// Exactly these words. ($ is doubled for systemd, which makes one of it.)
	CHECK(said.find("systemd-run [--user] [--collect] [--quiet] [--unit=kytyps5-MADE00001] [-p] [MemorySwapMax=0] [-p] [OOMPolicy=continue] [-E] [KYTYPS5_DETACHED=1] [-E] [KYTYPS5_SERIES_STEAM_DOWN=1] [-E] [KYTYPS5_END_SCREEN=1] [--] [" +
	                (m.bin / "kytyps5-run.sh").string() + "] [" + (m.at / "games/it's a \"game\" of $$HOME & more").string() + "] [--console-language=4] [--addcont-dir=/a b$$PATH]\n") != std::string::npos);
	CHECK(said.find("emulator [--game] [" + m.game.string() + "]") != std::string::npos && said.find("[--vr]") != std::string::npos);
	CHECK(said.find("play_on=headset vr=automatic detached=1 series=1 goes_on=\n") != std::string::npos && said.find("[steam-launcher.service]") != std::string::npos);
	CHECK(said.find("[stop]") == std::string::npos && said.find("[mask]") == std::string::npos); // Steam is left alone
	CHECK(!fs::exists(m.runtime / "kytyps5-next-start") && !run.HasEnded(title.id, NowUs()));
	// While it runs nothing else starts, nor the same once more.
	KytyLink::LibraryText text;
	CHECK(run.Start(title, PlayOn::AsSet, Id("MADE00002"), text) == RunAnswer::Failed && std::string_view(text.data()) == "Another game runs" && Count(m.Said(), "systemd-run") == 1);
	// But when this one has just said to the service that it ends, a start in its place waits until the program is gone.
	CHECK(run.Start(title, PlayOn::AsSet, title.id, text) == RunAnswer::NotYet && Count(m.Said(), "systemd-run") == 1 && fs::exists(m.runtime / "kytyps5-next-start"));
	fs::remove(m.runtime / "kytyps5-next-start");

	// The player leaves it.
	Put(m.at / "leaves", "");
	Put(m.at / "ends", "0");
	auto how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Quit && Within(COMES, [&] { return m.IsPutAway(); }));
	// On the screen, for this one start.
	Put(m.config / "vr/MADE00001", "automatic\n");
	CHECK(Start(run, title, PlayOn::OnScreen) == RunAnswer::Accepted && Within(COMES, [&] { return m.Runs() && Count(m.Said(), "\nemulator") == 2; }));
	CHECK(Within(COMES, [&] { return m.Said().find("play_on=screen vr=off") != std::string::npos; }) && Count(m.Said(), "[--vr]") == 1);

	// Restart game from the menu: the same run still, and still on the screen. It says so to the service (goes_on).
	Put(m.at / "ends", "75");
	CHECK(Within(COMES, [&] { return Count(m.Said(), "\nemulator") == 3 && m.Runs(); }) && Within(COMES, [&] { return m.Said().find("play_on=screen vr=off detached=1 series=1 goes_on=1") != std::string::npos; }));
	CHECK(!run.HasEnded(title.id, NowUs()) && !fs::exists(m.share / "data/.ended-MADE00001"));

	// It crashes: said at once, while the end screen is there for a minute.
	Put(m.at / "ends", "139");
	how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Crashed && std::string_view(how->text.data()) == "It crashed (SIGSEGV)" && Within(COMES, [&] { return m.Said().find("screen [It crashed (SIGSEGV)]") != std::string::npos; }));
	CHECK(m.ScriptIs("ended"));
	// That stays for what is no start that waits: how another title's next one is to be, which was started and did not come, and one that waited a minute ago.
	const auto next = m.runtime / "kytyps5-next-start";
	for (const auto& words: {"MADE00002 screen " + std::to_string(time(nullptr)), "MADE00002 waits " + std::to_string(time(nullptr) - 60)}) {
		Put(next, words + "\n");
		std::this_thread::sleep_for(std::chrono::milliseconds(300)); // (it looks each half second, by its clock)
		CHECK(m.ScriptIs("ended") && fs::exists(next));
	}
	fs::remove(next);
	// It gives way to a new start.
	CHECK(Start(run, title) == RunAnswer::NotYet && Within(COMES, [&] { return Start(run, title) == RunAnswer::Accepted; }));
	CHECK(Within(COMES, [&] { return Count(m.Said(), "\nemulator") == 4 && m.Runs(); }) && Within(COMES, [&] { return m.Said().ends_with("play_on= vr=automatic detached=1 series=1 goes_on=\n"); }));

	// It hangs, and hears nothing: ended from outside, and nothing is shown of it.
	const int bystander = fork();
	if (bystander == 0) {
		pause();
		std::_Exit(0);
	}
	const int emulator = m.Emulator();
	Put(m.at / "ends", "0");
	how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Unknown && Within(COMES, [&] { return m.IsPutAway(); })); // (it does not say who wanted that)
	CHECK(BeganAt(emulator) == 0);
	Put(m.at / "hangs", "");
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] { return Count(m.Said(), "\nemulator") == 5 && m.Runs(); }));
	std::this_thread::sleep_for(std::chrono::milliseconds(200)); // (until it has its trap)
	run.EndFromOutside(Id("MADE00009"), -1, NowUs()); // of another title: nothing ends
	CHECK(m.Runs());
	const auto screens = Count(m.Said(), "\nscreen");
	run.EndFromOutside(title.id, -1, NowUs());
	CHECK(!m.Runs() && BeganAt(bystander) != 0);
	how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Stopped && Within(COMES, [&] { return m.IsPutAway(); }) && Count(m.Said(), "\nscreen") == screens && !fs::exists(m.runtime / "kytyps5-stopped"));
	fs::remove(m.at / "hangs");
	(void)kill(bystander, SIGKILL);
	(void)waitpid(bystander, nullptr, 0);

	// Its unit is stopped, by a test's runner or by hand: no crash, and known by the script's word.
	const auto stop = [] { return RunProgram({"systemctl", "--user", "stop", "kytyps5-MADE00001"}, COMES) == 0; };
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] { return Count(m.Said(), "\nemulator") == 6 && m.Runs() && m.ScriptIs("runs"); }) && stop());
	how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Stopped && Within(COMES, [&] { return m.IsEmpty(); }));
	// While the end screen is there: it has crashed all the same.
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] { return Count(m.Said(), "\nemulator") == 7 && m.Runs(); }));
	Put(m.at / "ends", "139");
	CHECK(Within(COMES, [&] { return m.ScriptIs("ended"); }) && stop() && Within(COMES, [&] { return m.IsEmpty(); }));
	how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Crashed);
	// It has crashed, and the script, which looks every two seconds, does not know it yet: a crash as well.
	const auto quick = TextIn(m.stub / "sleep");
	Put(m.stub / "sleep", "#!/bin/sh\nexec /usr/bin/sleep 20\n", 0755);
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] { return Count(m.Said(), "\nemulator") == 8 && m.Runs(); }));
	const auto shell = TextIn(m.share / ".running-title");
	Put(m.at / "ends", "139");
	CHECK(Within(COMES, [&] { return BeganAt(std::atoi(shell.c_str() + shell.find("shell=") + 6)) == 0; }) && m.ScriptIs("runs") && stop());
	how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Crashed && std::string_view(how->text.data()) == "It crashed (SIGSEGV)" && Within(COMES, [&] { return m.IsEmpty(); }));
	Put(m.stub / "sleep", quick, 0755);

	// Its files are away, nobody is signed in, systemd does not want to.
	CHECK(Start(run, {.id = Id("MADE00002"), .path = m.at / "games/away"}) == RunAnswer::NoFiles);
	fs::remove(m.at / "screens/X0");
	CHECK(Start(run, title) == RunAnswer::NoScreen);
	Put(m.at / "screens/X0", "");
	Put(m.at / "no-systemd", "");
	CHECK(run.Start(title, PlayOn::InHeadset, {}, text) == RunAnswer::Failed && std::string_view(text.data()) == "Cannot be started" && !fs::exists(m.runtime / "kytyps5-next-start"));
}

// A title that takes no part in KytyLink, by its own settings: it runs at the TV, and whoever waits for it at an app is told so at once.
void OnlyAtTheMachine() {
	Machine           m("only");
	TitleRun          run(m.Where());
	const ListedTitle title {.id = Id("MADE00001"), .path = m.game};
	Put(m.config / "env/MADE00001", "KYTY_KYTYLINK=0\n");
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] { return m.Runs(); }));
	CHECK(!run.HasEnded(title.id, NowUs()) && run.Runs() && run.Runs()->alone && !run.Runs()->ended); // it runs, and nothing else starts
	KytyLink::LibraryText text;
	CHECK(run.Start(title, PlayOn::AsSet, {}, text) == RunAnswer::Failed && std::string_view(text.data()) == "Another game runs");
	// For the service it is one that never comes, whoever has started it; it is closed from outside, and its script puts it away as any other.
	MachineTitles machine({.list = m.at / "none.json", .art = m.at / "art", .places = m.Where(), .may_start = [](const auto&) { return true; }, .steam = {}});
	const auto    alone = machine.Alone();
	CHECK(alone && alone->title == title.id && !machine.HasEnded(title.id));
	machine.EndFromOutside(title.id, -1);
	std::optional<KytyLink::TitlesHere::Ended> how;
	CHECK(Within(COMES, [&] { return (how = machine.HasEnded(title.id)).has_value(); }) && how->why == RunEnd::Stopped && !machine.Alone());
	CHECK(Within(COMES, [&] { return m.IsPutAway(); }));
	// One that takes part is none of these.
	std::error_code ignored;
	fs::remove(m.config / "env/MADE00001", ignored);
	Put(m.config / "kytylink", "network\n");
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] { return m.Runs(); }) && run.Runs() && !run.Runs()->alone && !machine.Alone());
	Put(m.at / "ends", "0");
	CHECK(Within(COMES, [&] { return m.IsPutAway(); }));
}

// Ended from outside just when it comes to the emulator, on a machine that is so busy that the script's word on its shell takes a second.
void EndedAsItComes() {
	Machine           m("comes");
	TitleRun          run(m.Where());
	const ListedTitle title {.id = Id("MADE00001"), .path = m.game};
	CHECK(ChildrenOf(0).empty()); // (the system's first process would be one, and be told to end)
	Put(m.stub / "mv", "#!/bin/bash\n! grep -qs '^shell=[0-9]' \"$1\" || /usr/bin/sleep 1\nPATH=${PATH#*:} exec mv \"$@\"\n", 0755);
	Put(m.at / "hangs", "");
	// The emulator is there: then its shell is known, and it is found.
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] { return m.Runs(); }));
	run.EndFromOutside(title.id, -1, NowUs());
	CHECK(!m.Runs());
	auto how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Stopped && Within(COMES, [&] { return m.IsEmpty(); }));
}

// The same a moment sooner, when there is no emulator yet.
void EndedBeforeItComes() {
	Machine           m("before");
	TitleRun          run(m.Where());
	const ListedTitle title {.id = Id("MADE00001"), .path = m.game};
	// The shell is there and has not said so yet: no emulator comes after it.
	Put(m.stub / "mv", "#!/bin/bash\n! grep -qs '^shell=[0-9]' \"$1\" || /usr/bin/sleep 1\nPATH=${PATH#*:} exec mv \"$@\"\n", 0755);
	const auto says  = [&] {
        const auto text  = TextIn(m.share / ".running-title.new");
        const auto shell = text.find("\nshell=");
        return shell != std::string::npos && text[shell + 7] != '\n';
	};
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, says));
	run.EndFromOutside(title.id, -1, NowUs());
	auto how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Stopped && Within(COMES, [&] { return m.IsEmpty(); }) && Count(m.Said(), "\nemulator") == 0);
	// It has said so, and is about to start the emulator: none comes either.
	Put(m.stub / "mv", "#!/bin/bash\ngrep -qs '^shell=[0-9]' \"$1\" && says=1\nPATH=${PATH#*:} mv \"$@\"\n[ -z \"$says\" ] || /usr/bin/sleep 1\n", 0755);
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] {
		const auto text  = TextIn(m.share / ".running-title");
		const auto shell = text.find("\nshell=");
		return m.ScriptIs("runs") && shell != std::string::npos && text[shell + 7] != '\n';
	}));
	run.EndFromOutside(title.id, -1, NowUs());
	how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Stopped && Within(COMES, [&] { return m.IsEmpty(); }) && Count(m.Said(), "\nemulator") == 0);
	// The player starts it at the TV after that, and it crashes: that is shown, though the script before had no time to take the service's word away.
	fs::remove(m.stub / "mv");
	Put(m.runtime / "kytyps5-stopped", "MADE00001\n");
	CHECK(RunProgram({"systemd-run", "-E", "KYTYPS5_DETACHED=1", "-E", "KYTYPS5_SERIES_STEAM_DOWN=1", "-E", "KYTYPS5_END_SCREEN=1", "--", (m.bin / "kytyps5-run.sh").string(), m.game.string()}, COMES) == 0);
	CHECK(Within(COMES, [&] { return Count(m.Said(), "\nemulator") == 1 && m.Runs(); }));
	Put(m.at / "ends", "139");
	CHECK(Within(COMES, [&] { return m.Said().find("screen [It crashed (SIGSEGV)]") != std::string::npos; }));
}

// Ended from outside while it is restarted from the menu: there is no emulator then, and none comes.
void EndedAtARestart() {
	Machine           m("restart");
	TitleRun          run(m.Where());
	const ListedTitle title {.id = Id("MADE00001"), .path = m.game};
	const auto        ends = [&](size_t emulators) {
        const auto how = EndedSoon(run, "MADE00001");
        return how && how->why == RunEnd::Stopped && Within(COMES, [&] { return m.IsEmpty(); }) && Count(m.Said(), "\nemulator") == emulators;
	};
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] { return m.Runs() && m.ScriptIs("runs"); }));
	// Between the two: the script takes a second until it says that it runs again.
	Put(m.stub / "mv", "#!/bin/bash\n! grep -qs '^state=runs' \"$1\" || /usr/bin/sleep 1\nPATH=${PATH#*:} exec mv \"$@\"\n", 0755);
	Put(m.at / "ends", "75");
	CHECK(Within(COMES, [&] { return m.ScriptIs("ended"); }));
	run.EndFromOutside(title.id, -1, NowUs());
	CHECK(ends(1));
	fs::remove(m.stub / "mv");
	// In the same moment: it is told to end, and what it ends with is a restart.
	Put(m.at / "restarts", "");
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] { return Count(m.Said(), "\nemulator") == 2 && m.Runs() && m.ScriptIs("runs"); }));
	CHECK(Within(COMES, [&] { return m.Said().ends_with("restarts\n"); }));
	run.EndFromOutside(title.id, -1, NowUs());
	CHECK(ends(2));
}

// Processes that go while they are looked at, between the opening of their file and the reading: they are not there, and that is all.
void ThoseThatGo() {
	std::atomic_bool over {false};
	std::atomic_int  last {0};
	std::thread      comes([&] {
        while (!over) {
            const pid_t process = fork();
            if (process == 0) {
                _exit(0);
            }
            last = process;
            (void)waitpid(process, nullptr, 0);
        }
    });
	int there = 0;
	for (const auto until = NowUs() + 1500000; NowUs() < until;) {
		there += BeganAt(last) != 0 ? 1 : 0;
	}
	over = true;
	comes.join();
	std::printf("%d times it was there\n", there);
	CHECK(BeganAt(getpid()) != 0 && BeganAt(last) == 0);
}

// Ended from outside, and the script's shell does not go: after five seconds, and no later, the whole unit is told to.
void AShellThatStays() {
	Machine           m("stays");
	TitleRun          run(m.Where());
	const ListedTitle title {.id = Id("MADE00001"), .path = m.game};
	Put(m.bin / "kytyps5-run.sh", R"SH(#!/bin/bash
mkdir -p "$XDG_DATA_HOME/KytyPS5-Native"
( while :; do /usr/bin/sleep 100; done ) & # (as one whose emulator hangs in the kernel)
read -r -a f <<< "$(sed 's/.*) //' /proc/$$/stat)"
printf 'title=MADE00001\npid=%s\nbegan=%s\nunit=kytyps5-MADE00001\nshell=%s\nstate=runs\n' $$ "${f[19]}" $! > "$XDG_DATA_HOME/KytyPS5-Native/.running-title"
wait
)SH",
	    0755);
	CHECK(Start(run, title) == RunAnswer::Accepted && Within(COMES, [&] { return m.ScriptIs("runs"); }));
	const auto from = NowUs();
	run.EndFromOutside(title.id, -1, from);
	const auto took = NowUs() - from;
	std::printf("told to end the unit after %.1f s\n", static_cast<double>(took) / 1000000.0);
	CHECK(took >= 4900000 && took < 10000000 && m.Said().find("systemctl [--user] [stop] [--no-block] [kytyps5-MADE00001]\n") != std::string::npos);
	const auto how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Stopped && Within(COMES, [&] { return m.IsEmpty(); }));
}

void WithSteam() {
	Machine m("steam");
	Put(m.at / "steam-is", "active\n"); // it is meant to be there, and is not yet
	TitleRun          run(m.Where());
	const ListedTitle title {.id = Id("MADE00001"), .path = m.game, .steam = "12345678901234567890", .options = {"--keep-steam"}};
	CHECK(Start(run, title) == RunAnswer::NotYet && Count(m.Said(), "systemd-run") == 0);
	m.SteamUp();
	Put(m.runtime / "kytyps5-steam-back", "");
	CHECK(Start(run, title) == RunAnswer::NotYet); // a script still brings it back
	fs::remove(m.runtime / "kytyps5-steam-back");
	{
		auto slow            = m.Where();
		slow.steam_settles_s = 3600;
		TitleRun early(slow);
		CHECK(Start(early, title) == RunAnswer::NotYet); // it has only just begun
	}
	Put(m.at / "steam-12345678901234567890", m.game.string());
	CHECK(Start(run, title, PlayOn::InHeadset) == RunAnswer::Accepted && Within(COMES, [&] { return m.Runs(); }));
	const auto said = m.Said();
	CHECK(said.find("systemd-run [--user] [--collect] [--quiet] [--] [steam] [steam://rungameid/12345678901234567890]\nsteam [steam://rungameid/12345678901234567890]\n") != std::string::npos);
	CHECK(Within(COMES, [&] { return m.Said().find("play_on=headset vr=automatic detached= series= goes_on=\n") != std::string::npos; }));
	Put(m.at / "ends", "137");
	const auto how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Stopped);

	// Another one is there when it comes: it is quicker by a moment, and this one's script goes at once.
	const fs::path other = m.at / "games/other";
	Machine::Game(other, "MADE00002");
	Put(m.at / "steam-7", other.string());
	CHECK(Within(COMES, [&] { return Start(run, title) == RunAnswer::Accepted; }) && Within(COMES, [&] { return m.Runs(); }));
	Put(m.runtime / "kytyps5-next-start", "MADE00002 set " + std::to_string(time(nullptr)) + "\n"); // (as a second service would, for the test's sake)
	Put(m.stub / "rm", "#!/bin/bash\n[[ $* != *kytyps5-next-start* ]] || /usr/bin/sleep 0.5\nPATH=${PATH#*:} exec rm \"$@\"\n", 0755); // on a busy machine: what the script says last is still last
	TitleRun second(m.Where());
	CHECK(RunProgram({"systemd-run", "--", "steam", "steam://rungameid/7"}, COMES) == 0 && Within(COMES, [&] { return fs::exists(m.share / "data/.ended-MADE00002"); }));
	CHECK(TextIn(m.share / "data/.ended-MADE00002").find("why=not-started\ntext=Another game runs\n") != std::string::npos && m.Runs());
	CHECK(!fs::exists(m.runtime / "kytyps5-next-start")); // it was for this start, and not for the next one, which may be the player's at the TV
	fs::remove(m.stub / "rm");
	const auto lost = EndedSoon(second, "MADE00002");
	CHECK(lost && lost->why == RunEnd::NotStarted && std::string_view(lost->text.data()) == "Another game runs");
	Put(m.at / "ends", "0");
	const auto last = EndedSoon(run, "MADE00001");
	CHECK(last && last->why == RunEnd::Unknown);
}

// The entry "Steam": offered when it is switched on, and begun in a unit of its own, whose words are these.
void TheEntrySteam() {
	Machine        m("entry");
	const TitleRun run(m.Where());
	const auto     program = m.bin / "kyty_for_steam", choice = m.config / "kytylink-steam", busy = m.runtime / "kytylink.busy", ended = m.at / "steam-ended";
	Put(program, "#!/bin/bash\ntrap 'echo ended > \"" + ended.string() + "\"; exit 0' TERM\nwhile :; do sleep 0.05; done\n", 0755);
	const SteamHere       steam({.choice = choice, .program = program, .busy = busy}, run);
	KytyLink::LibraryText text;
	const auto            failed = [&](const char* why) { return steam.Start(text) == RunAnswer::Failed && std::string_view(text.data()) == why; };
	CHECK(!steam.Facts() && steam.Start(text) == RunAnswer::NotListed); // off by default
	const auto off = steam.Mark();
	for (const char* word: {"off", "", "only"}) {
		Put(choice, word);
		CHECK(!steam.Facts());
	}
	Put(choice, "on\n");
	CHECK(steam.Mark() != off && steam.Facts() && steam.Facts()->screen && steam.Facts()->files == KytyLink::TitleFiles::Away && SteamHere::Is(steam.Facts()->id));

	Put(m.at / "steam-is", "active\n");
	CHECK(steam.Start(text) == RunAnswer::NotYet); // Steam is on its way
	fs::remove(m.at / "steam-is");
	CHECK(failed("No Steam"));
	m.SteamUp();
	CHECK(failed("Desktop mode"));
	const auto  away = steam.Mark();
	const int   door = socket(AF_UNIX, SOCK_STREAM, 0);
	sockaddr_un at {.sun_family = AF_UNIX, .sun_path = {}};
	(m.runtime / "gamescope-0").string().copy(at.sun_path, sizeof(at.sun_path) - 1);
	CHECK(bind(door, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == 0);
	CHECK(steam.Mark() != away && steam.Facts()->files == KytyLink::TitleFiles::Here);

	Put(busy, "");
	const int sign = open(busy.c_str(), O_RDONLY | O_CLOEXEC);
	CHECK(flock(sign, LOCK_EX) == 0 && failed("System busy") && m.Said().find("systemd-run") == std::string::npos);
	close(sign);

	// Steam was started a moment ago, out of a title: not before it shows its page, and then at once, whatever its age.
	{
		auto places            = m.Where();
		places.steam_settles_s = 3600;
		const TitleRun  young(places);
		bool            shows = false;
		const SteamHere back({.choice = choice, .program = program, .busy = busy, .in_front = [&] { return shows; }}, young);
		CHECK(back.Start(text) == RunAnswer::NotYet && m.Said().find("systemd-run") == std::string::npos);
		shows = true;
		CHECK(back.Start(text) == RunAnswer::Accepted);
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		back.EndFromOutside();
		CHECK(Within(COMES, [&] { return back.HasEnded().has_value(); }));
		fs::remove(ended);
	}

	setenv("KYTY_KYTYLINK_SOUND", "0", 1);
	setenv("KYTY_KYTYLINK_SECRET", "/the/secret", 1); // lets nobody in there, and is not handed on; nor is what it has no use for
	setenv("KYTY_KYTYLINK_AT", "127.0.0.1", 1);
	CHECK(steam.Start(text) == RunAnswer::Accepted);
	unsetenv("KYTY_KYTYLINK_SOUND");
	unsetenv("KYTY_KYTYLINK_SECRET");
	unsetenv("KYTY_KYTYLINK_AT");
	CHECK(m.Said().find("KYTY_KYTYLINK_SECRET") == std::string::npos && m.Said().find("KYTY_KYTYLINK_AT") == std::string::npos);
	CHECK(m.Said().find("systemd-run [--user] [--collect] [--quiet] [--unit=kytylink-steam.service] [-p] [KillMode=mixed] [-p] [TimeoutStopSec=20] [-p] [MemoryHigh=768M] [-p] [MemoryMax=1G] ") != std::string::npos &&
	      m.Said().find("[-E] [KYTY_KYTYLINK_SOUND=0]") != std::string::npos &&
	      m.Said().find("[-E] [XDG_CONFIG_HOME=" + (m.at / "config").string() + "]") != std::string::npos && m.Said().find("[--] [" + program.string() + "] [--link-steam]\n") != std::string::npos);
	CHECK(!steam.HasEnded() && steam.Start(text) == RunAnswer::NotYet && std::string(text.data()) == "Still ending"); // the one before is still there
	Put(m.at / "entry-is", "deactivating\n"); // and somebody has stopped its unit
	CHECK(!steam.HasEnded() && steam.Start(text) == RunAnswer::NotYet && std::string(text.data()) == "Still ending");
	fs::remove(m.at / "entry-is");
	std::this_thread::sleep_for(std::chrono::milliseconds(200)); // (until it has its trap)
	steam.EndFromOutside();
	CHECK(Within(COMES, [&] { return fs::exists(ended); }) && Within(COMES, [&] { return steam.HasEnded().has_value(); })); // it was asked to, and not killed
	CHECK(m.Said().find("systemctl [--user] [kill] [--kill-whom=main] [--signal=TERM] [kytylink-steam.service]\n") != std::string::npos && m.Said().find("[stop] [kytylink-steam.service]") == std::string::npos); // nor will it be

	// A title of Kyty's that somebody starts at the machine is known from the first moment of its script on, before there is an emulator.
	MachineTitles machine({.list = m.at / "none.json", .art = m.at / "art", .places = m.Where(), .may_start = [](const auto&) { return true; }, .steam = {.choice = choice, .program = program, .busy = busy}});
	std::vector<KytyLink::TitleFacts> titles;
	CHECK(machine.Titles(titles) && titles.size() == 1 && titles[0].screen && !machine.Begins());
	Put(m.at / "steam-7", m.game.string());
	CHECK(RunProgram({"systemd-run", "--", "steam", "steam://rungameid/7"}, COMES) == 0 && Within(COMES, [&] { return machine.Begins().has_value(); }));
	CHECK(std::string_view(machine.Begins()->title.data()) == "MADE00001" && failed("Another game runs"));
	CHECK(Within(COMES, [&] { return m.Runs(); }));
	Put(m.at / "ends", "0");
	CHECK(Within(COMES, [&] { return !machine.Begins(); }) && Within(COMES, [&] { return m.IsPutAway(); }));
	close(door);
}

// The entry's pictures are put together from those of the Steam on this machine, one of each kind of file.
void SteamsPictures() {
	Machine              m("steams-pictures");
	const auto           steam = m.at / "steam-is-here", ground = steam / "steamui/images/defaultAppHero.jpg", sign = steam / "resource/icon_steam_vr.png", name = steam / "resource/steam_splash_fallback.tga";
	std::vector<uint8_t> pixels;
	const auto           paint = [&pixels](int width, int height, const std::function<std::array<uint8_t, 4>(int, int)>& colour) {
        pixels.clear();
        for (int i = 0; i < width * height; i++) {
            const auto c = colour(i % width, i / width);
            pixels.insert(pixels.end(), c.begin(), c.end());
        }
	};
	const auto put_ground = [&](uint8_t blue) { // blue, and red from where the piece of 16:9 ends
		std::string jpg;
		paint(1200, 360, [=](int x, int) { return x < 660 ? std::array<uint8_t, 4> {0, 0, blue, 255} : std::array<uint8_t, 4> {255, 0, 0, 255}; });
		CHECK(stbi_write_jpg_to_func(Append, &jpg, 1200, 360, 4, pixels.data(), 95) != 0);
		Put(ground, jpg);
	};
	fs::create_symlink(steam, m.at / "home/.steam/root");
	put_ground(200);
	Put(sign, Png(72, 72, 4, [](int x, int y) { return (x - 36) * (x - 36) + (y - 36) * (y - 36) < 900 ? std::array<uint8_t, 4> {255, 255, 255, 255} : std::array<uint8_t, 4> {0, 0, 0, 0}; }));
	std::string tga;
	paint(200, 80, [](int, int y) { return y < 40 ? std::array<uint8_t, 4> {255, 255, 0, 255} : std::array<uint8_t, 4> {0, 0, 0, 0}; });
	CHECK(stbi_write_tga_to_func(Append, &tga, 200, 80, 4, pixels.data()) != 0);
	Put(name, tga);

	const auto    choice = m.config / "kytylink-steam";
	MachineTitles machine({.list = m.at / "none.json", .art = m.at / "art", .places = m.Where(), .may_start = [](const auto&) { return true; }, .steam = {.choice = choice, .program = m.bin / "none", .busy = m.runtime / "busy"}});
	const auto    id = Id(Libs::LinkSteam::ENTRY_ID);
	KytyLink::TitlesHere::ArtCopy copy;
	const auto                    get = [&](ArtKind kind, ArtSize size, bool jpeg = true, bool runs = false) { return machine.Art(id, kind, size, jpeg, runs, copy); };
	const auto                    now = [&] {
        std::vector<KytyLink::TitleFacts> titles;
        CHECK(machine.Titles(titles) && titles.size() == 1 && titles[0].screen);
        return titles[0].art;
	};
	const auto look = [&] {
		const auto text = TextIn(copy.file);
		const auto seen = Look({reinterpret_cast<const uint8_t*>(text.data()), text.size()});
		CHECK(seen.width == static_cast<int>(copy.width) && seen.height == static_cast<int>(copy.height));
		return seen;
	};
	CHECK(get(ArtKind::Icon, ArtSize::Small) == ArtLack::NoArt); // it is switched off
	Put(choice, "on\n");
	const auto first = now();
	CHECK(first[0] != 0 && first[1] != 0 && first[2] != 0 && first[3] == 0 && first == now());
	CHECK(get(ArtKind::Icon, ArtSize::Small, true, true) == ArtLack::ArtLater); // a title runs

	CHECK(get(ArtKind::Icon, ArtSize::Large) == ArtLack::Comes && copy.stamp == first[0] && copy.width == 100 && copy.height == 100 && copy.coding == KytyLink::ArtCoding::Jpeg);
	auto seen = look(); // the sign in the middle of the ground
	CHECK(Near(seen.At(50, 50), {255, 255, 255, 255}, 6) && Near(seen.At(4, 4), {0, 0, 200, 255}, 8) && Near(seen.At(95, 95), {0, 0, 200, 255}, 8) && Near(seen.At(17, 17), {0, 0, 200, 255}, 8));
	CHECK(get(ArtKind::Icon, ArtSize::Large, true, true) == ArtLack::Comes); // kept

	CHECK(get(ArtKind::Background, ArtSize::Large) == ArtLack::Comes && copy.stamp == first[1] && copy.width == 640 && copy.height == 360);
	seen = look();
	CHECK(Near(seen.At(5, 5), {0, 0, 200, 255}, 8) && Near(seen.At(630, 350), {0, 0, 200, 255}, 8));

	CHECK(get(ArtKind::Logo, ArtSize::Large) == ArtLack::Comes && copy.stamp == first[2] && copy.width == 1920 && copy.height == 1080 && copy.coding == KytyLink::ArtCoding::Png);
	seen = look(); // clear but for the name, which is as large as it was
	CHECK(seen.At(5, 5)[3] == 0 && Near(seen.At(960, 520), {255, 255, 0, 255}, 2) && seen.At(960, 560)[3] == 0 && seen.At(857, 520)[3] == 0 && seen.At(863, 520)[3] == 255 && seen.At(1057, 520)[3] == 255 && seen.At(1063, 520)[3] == 0);
	CHECK(get(ArtKind::Logo, ArtSize::Small) == ArtLack::Comes && copy.width == 1280 && copy.height == 720);
	CHECK(get(ArtKind::Start, ArtSize::Small) == ArtLack::NoArt && get(ArtKind {9}, ArtSize::Small) == ArtLack::NoArt);

	// Steam brings itself up to date: another picture there is another one here.
	const auto before = machine.Revision();
	put_ground(90);
	CHECK(machine.Revision() != before && now()[0] != first[0] && now()[1] != first[1] && now()[2] == first[2]);
	CHECK(get(ArtKind::Background, ArtSize::Large) == ArtLack::Comes && Near(look().At(5, 5), {0, 0, 90, 255}, 8));
	// One that is not there or is nothing: without it.
	Put(name, "no picture");
	CHECK(now()[2] != 0 && get(ArtKind::Logo, ArtSize::Large) == ArtLack::NoArt);
	fs::remove(sign);
	CHECK(now()[0] == 0 && now()[1] != 0 && get(ArtKind::Icon, ArtSize::Large) == ArtLack::NoArt);
	fs::remove_all(steam);
	CHECK(now() == decltype(now()) {} && get(ArtKind::Background, ArtSize::Large) == ArtLack::NoArt);
}

// It never comes to the emulator, or the script never begins.
void NeverThere() {
	Machine           m("never");
	TitleRun          run(m.Where());
	const ListedTitle title {.id = Id("MADE00001"), .path = m.game};
	const fs::path    script = m.bin / "kytyps5-run.sh";
	fs::rename(script, m.bin / "aside");
	Put(script, "#!/bin/bash\nexit 0\n", 0755);
	CHECK(Start(run, title) == RunAnswer::Accepted && !run.HasEnded(title.id, NowUs()));
	std::optional<KytyLink::TitlesHere::Ended> how; // as soon as the unit is gone, which is looked at every two seconds
	CHECK(Within(COMES, [&] { return (how = run.HasEnded(title.id, NowUs() + TitleRun::GOES_US + 1000)).has_value(); }) && how->why == RunEnd::NotStarted);
	Put(script, "#!/bin/bash\nsleep 100\n", 0755);
	CHECK(Start(run, title) == RunAnswer::Accepted && !run.HasEnded(title.id, NowUs() + TitleRun::GOES_US + 1000));
	run.EndFromOutside(title.id, -1, NowUs());
	how = EndedSoon(run, "MADE00001");
	CHECK(how && how->why == RunEnd::Stopped && Within(COMES, [&] { return RunProgram({"systemctl", "--user", "is-active", "--quiet", "kytyps5-MADE00001"}, COMES) != 0; }));
	fs::rename(m.bin / "aside", script);
	// By Steam nobody knows of a unit: after two minutes it is given up.
	m.SteamUp();
	Put(m.stub / "steam", "#!/bin/sh\n", 0755);
	const ListedTitle by_steam {.id = Id("MADE00001"), .path = m.game, .steam = "7"};
	CHECK(Start(run, by_steam) == RunAnswer::Accepted && !run.HasEnded(title.id, NowUs() + 100000000));
	how = run.HasEnded(title.id, NowUs() + 121000000);
	CHECK(how && how->why == RunEnd::NotStarted);
	// One that runs without the script, and is gone without a word: the service takes that for a crash, and asks no more. That has to be so each time.
	const uint64_t now = NowUs();
	uint64_t       at  = now;
	for (; at < now + KytyLink::LinkService::ENDS_US + 100000; at += 100000) {
		CHECK(!run.HasEnded(Id("MADE00005"), at));
	}
	const uint64_t again = at + 60000000;
	for (at = again; at < again + KytyLink::LinkService::ENDS_US + 100000; at += 100000) {
		CHECK(!run.HasEnded(Id("MADE00005"), at));
	}
	CHECK(Within(COMES, [&] { return (how = run.HasEnded(Id("MADE00005"), at += 100000)).has_value(); }) && how->why == RunEnd::Unknown); // one that was to go on, and does not
}

// What an app is told of an error is what the end screen says, and that never says where a file lies (docs/SECURITY.md of the library).
void NoPlaces() {
	Machine           m("places");
	TitleRun          run(m.Where());
	const ListedTitle title {.id = Id("MADE00001"), .path = m.game};
	for (const auto& file: {m.game / "data/one two.bin", m.at / "home/.config/three.bin", fs::path("/mnt/a drive/three.bin")}) {
		Put(m.at / "last-words", "--- Error ---\nCannot read '" + file.string() + "': no such file\n in /src/kyty/place.cpp:12\n");
		CHECK(Within(COMES, [&] { return Start(run, title) == RunAnswer::Accepted; }) && Within(COMES, [&] { return m.Runs(); }));
		Put(m.at / "ends", "65");
		const auto        how  = EndedSoon(run, "MADE00001");
		const std::string text = how ? how->text.data() : "";
		CHECK(how && how->why == RunEnd::Crashed && text.starts_with("Kyty stopped: Cannot read '.../") && text.find(file.filename().string()) != std::string::npos);
		for (const char* place: {"game\"", "/tmp", "home", "mnt", "drive", "data", "src"}) {
			CHECK(text.find(place) == std::string::npos);
		}
	}
}

// ---- All of it, as a program of its own

// An app that knows the secret, at the library.
struct App {
	KytyLink::Line               line;
	KytyLink::SystemNow          now;
	std::vector<KytyLink::TitleFacts> titles;
	uint32_t                     of = 0;
	std::optional<KytyLink::RunReply> reply;
	std::optional<KytyLink::ArtHead>  head;
	std::string                  picture;
	bool                         over = false;
	uint32_t                     number = 0;

	bool Enter(const KytyLink::Address& to, const KytyLink::SessionSecret& secret) {
		KytyLink::Error     error;
		KytyLink::TcpSocket socket;
		return socket.Connect(to, NowUs() + 2000000, error) && line.Begin(std::move(socket), KytyLink::Introduction {secret}, NowUs() + 2000000, error) &&
		       Say(KytyLink::WriteEnter({.instance = {1, 2, 3}}, m_out));
	}
	bool Say(size_t size) { return line.Say(std::span<const uint8_t>(m_out).first(size)); }
	bool Start(const char* id, uint32_t ends = 0) { return Say(KytyLink::WriteStartAsk({.number = ++number, .title = Id(id), .ends = ends}, m_out)); }
	bool Close(uint32_t run, bool outside = false) { return Say(KytyLink::WriteCloseAsk({.number = ++number, .run = run, .outside = outside}, m_out)); }
	bool Picture(const char* id) {
		head.reset();
		picture.clear();
		return Say(KytyLink::WriteArtAsk({.number = ++number, .title = Id(id), .kind = ArtKind::Icon, .size = ArtSize::Small}, m_out));
	}
	bool Until(int ms, const std::function<bool()>& is) {
		for (const auto end = NowUs() + static_cast<uint64_t>(ms) * 1000; !is();) {
			std::span<const uint8_t> message;
			const auto               got = line.Hear(std::min(end, NowUs() + 50000), message);
			if (got == KytyLink::Line::Got::Lost || got == KytyLink::Line::Got::Closed) {
				over = true;
				return is();
			}
			if (got == KytyLink::Line::Got::Message) {
				Take(message);
			} else if (NowUs() >= end) {
				return false;
			}
		}
		return true;
	}

private:
	void Take(std::span<const uint8_t> message) {
		KytyLink::SystemNow   as_is;
		KytyLink::LibraryHead library;
		KytyLink::TitleFacts  title;
		KytyLink::RunReply    answer;
		KytyLink::ArtHead     art;
		KytyLink::ArtPiece    piece;
		if (KytyLink::ReadSystemNow(message, as_is)) {
			now = as_is;
		} else if (KytyLink::ReadLibraryHead(message, library)) {
			titles.clear();
			of = library.titles;
		} else if (KytyLink::ReadTitleFacts(message, title)) {
			titles.push_back(title);
		} else if (KytyLink::ReadRunReply(message, answer)) {
			reply = answer;
		} else if (KytyLink::ReadArtHead(message, art)) {
			head = art;
		} else if (KytyLink::ReadArtPiece(message, piece)) {
			picture.append(reinterpret_cast<const char*>(piece.bytes.data()), piece.bytes.size());
		}
	}
	std::array<uint8_t, KytyLink::MAX_CONTROL> m_out {};
};

uint16_t FreePort() {
	const int   fd = socket(AF_INET, SOCK_STREAM, 0);
	sockaddr_in at {};
	at.sin_family      = AF_INET;
	at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	socklen_t size     = sizeof(at);
	CHECK(bind(fd, reinterpret_cast<sockaddr*>(&at), sizeof(at)) == 0 && getsockname(fd, reinterpret_cast<sockaddr*>(&at), &size) == 0);
	close(fd);
	return ntohs(at.sin_port);
}

struct Program {
	pid_t id = 0;
	explicit Program(const fs::path& log) {
		id = fork();
		if (id == 0) {
			std::freopen(log.c_str(), "a", stdout);
			std::setvbuf(stdout, nullptr, _IOLBF, 0);
			std::exit(Main(1000000));
		}
	}
	~Program() { (void)End(SIGKILL); }
	int End(int by = SIGTERM) { // its status
		int status = -1;
		if (id > 0) {
			(void)kill(id, by);
			(void)waitpid(id, &status, 0);
			id = 0;
		}
		return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	}
	[[nodiscard]] long Kb(const char* what) const {
		const auto text = TextIn("/proc/" + std::to_string(id) + "/status");
		const auto at   = text.find(what);
		return at != std::string::npos ? std::strtol(text.c_str() + at + std::strlen(what), nullptr, 10) : 0;
	}
};

// The service as it runs beside the games, with a machine of its own.
struct Serving {
	Machine                 m;
	const uint16_t          port = FreePort();
	const fs::path          keys = m.config / "kytylink.d", log = m.at / "service.log", screen = "/tmp/.X11-unix/X" + std::to_string(getpid());
	const KytyLink::Address at   = KytyLink::Address::Loopback(KytyLink::Family::V4, port);
	std::optional<Program>  service;
	KytyLink::Error         error;
	KytyLink::SessionSecret secret;

	explicit Serving(const char* name): m(name) {
		const auto icon = Png(512, 512, 3, [](int, int) { return std::array<uint8_t, 4> {66, 0, 0, 255}; });
		Put(m.game / "sce_sys/icon0.png", icon);
		Put(m.config / "kytylink", "network\n");
		Put(keys / "secret", std::string(64, 'a') + "\n");
		(void)chmod(keys.c_str(), 0700);
		const auto entry = [](const std::string& id, const fs::path& path) { return R"({"id": ")" + id + R"(", "name": "Game )" + id + R"(", "path": ")" + path.string() + "\"}"; };
		fs::path   plain = m.at / "games/plain";
		fs::copy(m.game, plain, fs::copy_options::recursive);
		Put(keys / "titles.json", R"({"version": 1, "titles": [)" + entry("MADE00001", plain) + "," + entry("MADE00002", m.at / "games/away") + "]}");
		setenv("KYTY_KYTYLINK_AT", "127.0.0.1", 1);
		setenv("KYTY_KYTYLINK_PORT", std::to_string(port).c_str(), 1);
		setenv("KYTY_KYTYLINK_RUN", (m.bin / "kytyps5-run.sh").c_str(), 1);
		std::error_code ignored; // (a screen for the service, which looks where they are)
		fs::create_directories("/tmp/.X11-unix", ignored);
		Put(screen, "");
		service.emplace(log);
		CHECK(KytyLink::ReadSecretFile(keys / "secret", secret, error));
		CHECK(Within(COMES, [&] { return TextIn(log).find("the service is ready at 127.0.0.1:" + std::to_string(port)) != std::string::npos; }));
	}
	~Serving() {
		std::error_code ignored;
		fs::remove(screen, ignored);
		unsetenv("KYTY_KYTYLINK_AT");
		unsetenv("KYTY_KYTYLINK_PORT");
	}
	Serving(const Serving&)            = delete;
	Serving& operator=(const Serving&) = delete;
};

void AsAProgram() {
	Serving         s("program");
	Machine&        m       = s.m;
	Program&        service = *s.service;
	const auto&     keys    = s.keys;
	const auto&     log     = s.log;
	const auto&     at      = s.at;
	const auto&     secret  = s.secret;
	KytyLink::Error error;
	CHECK(TextIn("/proc/" + std::to_string(service.id) + "/comm") == "KytyLink\n"); // whoever looks for a game by the program's name does not find it
	const long alone = service.Kb("VmRSS:");
	{
		App app;
		CHECK(app.Enter(at, secret) && app.Until(COMES, [&] { return app.of == 2 && app.titles.size() == 2 && app.now.may_start; }));
		CHECK(app.now.step == RunStep::Nothing && std::string_view(app.titles[0].name.data()) == "Game MADE00001" && app.titles[0].art[0] != 0 && app.titles[1].files == KytyLink::TitleFiles::Away);
		CHECK(app.Picture("MADE00001") && app.Until(COMES, [&] { return app.head && app.head->bytes != 0 && app.picture.size() == app.head->bytes; }) && app.head->width == 256);
		CHECK(Look({reinterpret_cast<const uint8_t*>(app.picture.data()), app.picture.size()}).At(9, 9)[0] == 66);
		CHECK(app.Picture("MADE00002") && app.Until(COMES, [&] { return app.head.has_value(); }) && app.head->lack == ArtLack::NoArt);

		// One that is not on the list starts nothing.
		CHECK(app.Start("MADE00009") && app.Until(COMES, [&] { return app.reply.has_value(); }) && app.reply->what == RunAnswer::NotListed);
		app.reply.reset();
		CHECK(app.Start("MADE00002") && app.Until(COMES, [&] { return app.reply.has_value(); }) && app.reply->what == RunAnswer::NoFiles && m.Said().find("systemd-run") == std::string::npos);

		// A start; the emulator here never attaches. It is closed from outside all the same.
		app.reply.reset();
		CHECK(app.Start("MADE00001") && app.Until(COMES, [&] { return app.reply.has_value() && app.now.step == RunStep::Starting; }) && app.reply->what == RunAnswer::Accepted);
		CHECK(Within(COMES, [&] { return m.Runs(); }));
		const uint32_t run = app.now.run;
		CHECK(app.Close(run) && app.Until(COMES, [&] { return app.now.step == RunStep::NoAnswer; }) && m.Runs());
		CHECK(app.Close(run, true) && app.Until(COMES, [&] { return app.now.step == RunStep::Nothing; }) && !m.Runs() && app.now.last && app.now.last->run == run && app.now.last->why == RunEnd::Stopped);

		// A title that takes part: it has the run, and its end is what it says.
		KytyLink::TitleAtService  title;
		KytyLink::AtServiceSettings there {.socket = keys / "title", .attach = {.title = Id("MADE00001")}};
		CHECK(title.Begin(there, error) && title.Now() == KytyLink::TitleAtService::State::Attached && title.HasDoor());
		title.Say({.step = RunStep::Running, .takes_app = true});
		CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Running && app.now.takes_app; }));
		KytyLink::LibraryText who;
		CHECK(app.Close(app.now.run) && Within(COMES, [&] { return title.Asked(who); }));
		title.End({.why = RunEnd::Quit});
		CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Nothing && app.now.last->why == RunEnd::Asked; }));

		// A one-time set-up before a title: it loads, for as long as that takes, and the title that comes then has the same run. (Its switch is read once.)
		setenv("KYTY_KYTYLINK", "1", 1);
		setenv("XDG_CONFIG_HOME", m.config.parent_path().c_str(), 1);
		uint32_t set_up = 0;
		{
			Libs::Link::SetupThere setup("MADE00001");
			CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Loading; }) && !app.now.takes_app && std::string_view(app.now.name.data()) == "Game MADE00001" && !setup.Asked());
			set_up = app.now.run;
		}
		CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Starting; }) && app.now.run == set_up);
		{
			KytyLink::TitleAtService then;
			CHECK(then.Begin(there, error) && app.Until(COMES, [&] { return app.now.step == RunStep::Loading; }) && app.now.run == set_up);
			then.End({.why = RunEnd::Quit});
			CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Nothing; }));
		}
		{ // closed from there: nothing comes any more
			Libs::Link::SetupThere setup("MADE00001");
			CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Loading; }) && app.Close(app.now.run) && Within(COMES, [&] { return setup.Asked(); }) && !setup.Asked());
		}
		CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Nothing && app.now.last->why == RunEnd::Asked; }));
	}
	const long after = service.Kb("VmRSS:");
	std::printf("the service has %ld MB, and after an app was there %ld MB (at most %ld MB)\n", alone / 1024, after / 1024, service.Kb("VmHWM:") / 1024);
	CHECK(alone < 20 * 1024 && after < 20 * 1024);
	std::string open;
	for (const auto& fd: fs::directory_iterator("/proc/" + std::to_string(service.id) + "/fd")) {
		std::error_code ignored;
		open += fs::read_symlink(fd.path(), ignored).string() + "\n";
	}
	CHECK(open.find("/dev/dri") == std::string::npos && open.find("/dev/nvidia") == std::string::npos && open.find("/dev/kfd") == std::string::npos);

	// A second one changes nothing for the first.
	{
		Program second(m.at / "second.log");
		CHECK(Within(COMES, [&] { return TextIn(m.at / "second.log").find("the service waits") != std::string::npos; }));
		CHECK(second.End() == 0);
	}
	// Switched off: the app hears it, and the program waits to be ended.
	App app;
	CHECK(app.Enter(at, secret) && app.Until(COMES, [&] { return app.of == 2; }));
	fs::remove(m.config / "kytylink");
	CHECK(app.Until(COMES, [&] { return app.over; }) && app.line.Word().reason == KytyLink::CloseReason::Left && std::string_view(app.line.Word().text.data()) == "Switched off");
	CHECK(BeganAt(service.id) != 0 && service.End() == 0);
	CHECK(!fs::exists(keys / "control") && fs::exists(keys / "service.lock"));
}

// Its player leaves a title by the menu, and it crashes after that: the app hears of a quit, and the log of the crash.
void LeftAndCrashed() {
	Serving                           s("left");
	Machine&                          m = s.m;
	KytyLink::Error                   error;
	const KytyLink::AtServiceSettings there {.socket = s.keys / "title", .attach = {.title = Id("MADE00001")}};
	App                               app;
	CHECK(app.Enter(s.at, s.secret) && app.Until(COMES, [&] { return app.of == 2 && app.titles.size() == 2 && app.now.may_start; }));

	// One of which no script ever says how it ended. The log waits for that no longer when there is another title.
	KytyLink::TitleAtService other;
	CHECK(other.Begin({.socket = s.keys / "title", .attach = {.title = Id("MADE00005")}}, error));
	other.Say({.step = RunStep::Running, .takes_app = true});
	CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Running; }));
	app.Until(2500, [] { return false; }); // (the service looks every two seconds)
	other.End({.why = RunEnd::Quit});
	CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Nothing; }));

	// First the title says itself that it was a quit. Then it cannot any more, and it is the script's word, by its real clock: that comes before the service takes the title for crashed, though
	// the exit video is longer than that.
	const std::string crash = "MADE00001 went wrong while it was quitting: It crashed (SIGSEGV)";
	for (const bool says: {true, false}) {
		if (!says) {
			Put(m.stub / "sleep", "#!/bin/sh\nexec /usr/bin/sleep \"$1\"\n", 0755);
			Put(m.config / "exit.webm", "");
			Put(m.at / "video", "8");
		}
		bool starts = false;
		for (int i = 0; i < 20 && !starts; i++) { // (not in the first seconds after an end)
			app.reply.reset();
			starts = app.Start("MADE00001") && app.Until(1000, [&] { return app.reply.has_value(); }) && app.reply->what == RunAnswer::Accepted;
			app.Until(starts ? 0 : 500, [] { return false; });
		}
		CHECK(starts && app.Until(COMES, [&] { return m.Runs(); }));
		{
			KytyLink::TitleAtService again;
			CHECK(again.Begin(there, error));
			again.Say({.step = RunStep::Running, .takes_app = true});
			CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Running; }));
			app.Until(2500, [] { return false; });
			Put(m.at / "leaves", "");
			Put(m.at / "ends", "139");
			if (says) {
				again.End({.why = RunEnd::Quit});
			}
		}
		CHECK(app.Until(COMES, [&] { return app.now.step == RunStep::Nothing; }) && app.now.last && app.now.last->why == RunEnd::Quit && app.now.last->text[0] == '\0');
		CHECK(Within(COMES, [&] { return Count(TextIn(s.log), crash) == (says ? 1 : 2); }));
	}
}

#define CASE(name) {#name, name}
constexpr SideBySide::Case<void (*)()> CASES[] = {
	CASE(WithoutSteam), CASE(EndedAsItComes), CASE(AsAProgram), CASE(LeftAndCrashed), CASE(EndedAtARestart), CASE(EndedBeforeItComes), CASE(NoPlaces),
	CASE(WithSteam), CASE(TheEntrySteam), CASE(SteamsPictures), CASE(OnlyAtTheMachine), CASE(AShellThatStays), CASE(ThoseThatGo), CASE(Pictures), CASE(NeverThere),
	CASE(DdsPictures), CASE(DdsArt), CASE(OneForThePlugin), CASE(Art), CASE(Blocks), CASE(TheList)};
#undef CASE

} // namespace

int main(int argc, char** argv) {
	int         code = 0;
	const auto* mine = argc < 2 ? nullptr : SideBySide::Mine(argv[1], std::span(CASES), code);
	if (mine != nullptr) {
		Machine::g_path = std::getenv("PATH");
		std::setvbuf(stdout, nullptr, _IOLBF, 0);
		mine->run();
	} else if (argc < 2 && (code = SideBySide::All(std::span(CASES))) == 0) {
		std::printf("LinkServiceTests: ok\n");
	}
	return code;
}
