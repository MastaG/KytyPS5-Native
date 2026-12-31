#include "libs/shareCapture.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#include "stb_image.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <unistd.h>

namespace {
using namespace Libs::Share;

#define CHECK(condition)                                                                           \
	do {                                                                                           \
		if (!(condition)) {                                                                        \
			std::fprintf(stderr, "ShareCaptureTests:%d: %s\n", __LINE__, #condition);              \
			std::abort();                                                                          \
		}                                                                                          \
	} while (false)

template <class T>
Picture Of(TexelForm form, std::vector<T> texels, bool hdr = false, bool linear = false) {
	Picture picture {.width = static_cast<uint32_t>(texels.size() * sizeof(T) / TexelBytes(form)), .height = 1, .form = form, .hdr = hdr, .linear = linear};
	picture.texels.resize(texels.size() * sizeof(T));
	std::memcpy(picture.texels.data(), texels.data(), picture.texels.size());
	return picture;
}

using Bytes = std::vector<uint8_t>;

void ReadsEveryForm() {
	CHECK((ToRgb(Of<uint32_t>(TexelForm::Rgba8, {0xff302010u})) == Bytes {0x10, 0x20, 0x30}));
	CHECK((ToRgb(Of<uint32_t>(TexelForm::Bgra8, {0xff302010u})) == Bytes {0x30, 0x20, 0x10}));
	CHECK((ToRgb(Of<uint32_t>(TexelForm::Rgb10, {1023u})) == Bytes {255, 0, 0}));
	CHECK((ToRgb(Of<uint32_t>(TexelForm::Bgr10, {1023u})) == Bytes {0, 0, 255}));
	CHECK((ToRgb(Of<uint16_t>(TexelForm::Half, {0x3c00, 0x0000, 0xbc00, 0x3c00})) == Bytes {255, 0, 0})); // 1, 0, -1
}

void ConvertsHdr() {
	const auto grey = [](uint32_t code) { return ToRgb(Of<uint32_t>(TexelForm::Rgb10, {code | code << 10u | code << 20u}, true)); };
	// Black, the brightest, and 100 nits, which are half of white (203): 255 * (100 / 203)^(1 / 2.2) = 185.
	CHECK((grey(0) == Bytes {0, 0, 0}));
	CHECK((grey(1023) == Bytes {255, 255, 255}));
	for (const int c: grey(520)) CHECK(std::abs(c - 185) <= 1);
	// It never falls.
	for (uint32_t code = 1, before = 0; code < 1024; code++) {
		const uint32_t now = grey(code)[1];
		CHECK(now >= before);
		before = now;
	}
	// 100 nits said in nits: 0x5640 is 100 as a half.
	for (const int c: ToRgb(Of<uint16_t>(TexelForm::Half, {0x5640, 0x5640, 0x5640, 0x3c00}, true, true))) CHECK(std::abs(c - 185) <= 1);
}

void Saves(const std::filesystem::path& folder) {
	Picture picture {.width = 16, .height = 8};
	for (int i = 0; i < 16 * 8; i++) picture.texels.insert(picture.texels.end(), {200, 100, 50, 255});
	const auto first = SaveJpeg(picture, folder / "new", "shot"), second = SaveJpeg(picture, folder / "new", "shot");
	CHECK(first.filename() == "shot.jpg" && second.filename() == "shot_2.jpg");
	int   width = 0, height = 0, components = 0;
	auto* read = stbi_load(first.c_str(), &width, &height, &components, 3);
	CHECK(read != nullptr && width == 16 && height == 8);
	CHECK(std::abs(read[0] - 200) < 4 && std::abs(read[1] - 100) < 4 && std::abs(read[2] - 50) < 4);
	stbi_image_free(read);
	CHECK(SaveJpeg(picture, first, "shot").empty()); // a file where the folder should be
}

void GivesEachRequestItsFrame() {
	using namespace std::chrono_literals;
	CHECK(TakeAsked() == nullptr);
	const auto one = std::make_shared<Capture>(), two = std::make_shared<Capture>();
	Ask(one);
	Ask(two);
	CHECK(TakeAsked() == one && TakeAsked() == two && TakeAsked() == nullptr);
	CHECK(!two->Wait(1ms)); // nobody gave
	std::thread presenter([&] { one->Give(Picture {.width = 7}); });
	const auto  given = one->Wait(10s);
	presenter.join();
	CHECK(given && given->width == 7);
	two->Give(std::nullopt);
	CHECK(!two->Wait(10s));
}

} // namespace

int main() {
	char folder[] = "/tmp/kyty-share-capture-XXXXXX";
	CHECK(mkdtemp(folder) != nullptr);
	ReadsEveryForm();
	ConvertsHdr();
	Saves(folder);
	GivesEachRequestItsFrame();
	std::filesystem::remove_all(folder);
	return 0;
}
