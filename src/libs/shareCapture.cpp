#include "libs/shareCapture.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <deque>
#include <fstream>
#include <utility>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBIWDEF static inline
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

namespace Libs::Share {

namespace {

using Rgb = std::array<float, 3>;

std::mutex                           g_mutex;
std::deque<std::shared_ptr<Capture>> g_asked;
std::atomic<bool>                    g_any {false};

float FromHalf(uint16_t half) {
	const int   exponent = (half >> 10u) & 0x1f;
	const float mantissa = static_cast<float>(half & 0x3ffu);
	if ((half & 0x8000u) != 0) return 0.0f; // (no colour is negative)
	if (exponent == 0) return std::ldexp(mantissa, -24);
	if (exponent == 31) return 65504.0f;
	return std::ldexp(mantissa + 1024.0f, exponent - 25);
}

Rgb Texel(const uint8_t* at, TexelForm form) {
	if (form == TexelForm::Half) {
		std::array<uint16_t, 3> half {};
		std::memcpy(half.data(), at, sizeof(half));
		return {FromHalf(half[0]), FromHalf(half[1]), FromHalf(half[2])};
	}
	uint32_t bits = 0;
	std::memcpy(&bits, at, sizeof(bits));
	const bool     ten  = form == TexelForm::Rgb10 || form == TexelForm::Bgr10;
	const uint32_t size = ten ? 10u : 8u, most = (1u << size) - 1u;
	Rgb            rgb {};
	for (uint32_t c = 0; c < 3; c++) {
		rgb[c] = static_cast<float>((bits >> (size * c)) & most) / static_cast<float>(most);
	}
	if (form == TexelForm::Bgra8 || form == TexelForm::Bgr10) std::swap(rgb[0], rgb[2]);
	return rgb;
}

float NitsOfPq(float pq) {
	const float powered = std::pow(std::clamp(pq, 0.0f, 1.0f), 32.0f / 2523.0f);
	return 10000.0f * std::pow(std::max(powered - 3424.0f / 4096.0f, 0.0f) / (2413.0f / 128.0f - (2392.0f / 128.0f) * powered), 16384.0f / 2610.0f);
}

// Hdr10ToSdr of gpu_video_out_hdr10_to_sdr.inc, Natural, before its gamma.
Rgb HdrToLinear(const Rgb& nits) {
	constexpr float WHITE = 203.0f, KNEE = 0.75f;
	const auto&     n = nits;
	Rgb             linear {(1.660491f * n[0] - 0.587641f * n[1] - 0.072850f * n[2]) / WHITE,
	                        (-0.124550f * n[0] + 1.132900f * n[1] - 0.008349f * n[2]) / WHITE,
	                        (-0.018151f * n[0] - 0.100579f * n[1] + 1.118730f * n[2]) / WHITE};
	for (auto& c: linear) c = std::max(c, 0.0f);
	const float luma = 0.2126f * linear[0] + 0.7152f * linear[1] + 0.0722f * linear[2];
	if (luma > KNEE) {
		const float span = 1.0f - KNEE, over = (luma - KNEE) / span, white = (10000.0f / WHITE - KNEE) / span;
		const float shown = KNEE + span * over * (1.0f + over / (white * white)) / (1.0f + over);
		for (auto& c: linear) c *= shown / luma;
	}
	return linear;
}

} // namespace

void Capture::Give(std::optional<Picture> picture) {
	{
		std::lock_guard lock(m_mutex);
		m_picture = std::move(picture);
		m_done    = true;
	}
	m_given.notify_all();
}

std::optional<Picture> Capture::Wait(std::chrono::milliseconds most) {
	std::unique_lock lock(m_mutex);
	m_given.wait_for(lock, most, [this] { return m_done; });
	return std::exchange(m_picture, std::nullopt);
}

void Ask(std::shared_ptr<Capture> capture) {
	std::lock_guard lock(g_mutex);
	g_asked.push_back(std::move(capture));
	g_any.store(true, std::memory_order_release);
}

std::shared_ptr<Capture> TakeAsked() {
	if (!g_any.load(std::memory_order_acquire)) return nullptr;
	std::lock_guard lock(g_mutex);
	auto            capture = std::move(g_asked.front());
	g_asked.pop_front();
	g_any.store(!g_asked.empty(), std::memory_order_release);
	return capture;
}

std::vector<uint8_t> ToRgb(const Picture& picture) {
	// PQ and gamma by table: a 4K picture has 8 million pixels.
	std::array<float, 1024>   nits {};
	std::array<uint8_t, 4096> gamma {};
	if (picture.hdr) {
		for (size_t i = 0; i < nits.size(); i++) nits[i] = NitsOfPq(static_cast<float>(i) / 1023.0f);
		// (over the square root, which has the dark levels far enough apart)
		for (size_t i = 0; i < gamma.size(); i++) gamma[i] = static_cast<uint8_t>(std::lround(255.0f * std::pow(static_cast<float>(i) / 4095.0f, 2.0f / 2.2f)));
	}
	const size_t         count = static_cast<size_t>(picture.width) * picture.height, bytes = TexelBytes(picture.form);
	std::vector<uint8_t> out(count * 3);
	for (size_t i = 0; i < count; i++) {
		Rgb rgb = Texel(picture.texels.data() + i * bytes, picture.form);
		if (picture.hdr) {
			for (auto& c: rgb) c = picture.linear ? std::clamp(c, 0.0f, 10000.0f) : nits[static_cast<size_t>(std::lround(std::clamp(c, 0.0f, 1.0f) * 1023.0f))];
			rgb = HdrToLinear(rgb);
		}
		for (size_t c = 0; c < 3; c++) {
			const float value = std::clamp(rgb[c], 0.0f, 1.0f);
			out[i * 3 + c]    = picture.hdr ? gamma[static_cast<size_t>(std::lround(std::sqrt(value) * 4095.0f))] : static_cast<uint8_t>(std::lround(value * 255.0f));
		}
	}
	return out;
}

std::filesystem::path SaveJpeg(const Picture& picture, const std::filesystem::path& folder, const std::string& name) {
	std::error_code error;
	std::filesystem::create_directories(folder, error);
	auto path = folder / (name + ".jpg");
	for (int i = 2; std::filesystem::exists(path, error); i++) path = folder / (name + "_" + std::to_string(i) + ".jpg");

	const auto    rgb = ToRgb(picture);
	std::ofstream file(path, std::ios::binary);
	stbi_write_jpg_to_func([](void* to, void* data, int size) { static_cast<std::ofstream*>(to)->write(static_cast<const char*>(data), size); }, &file,
	                       static_cast<int>(picture.width), static_cast<int>(picture.height), 3, rgb.data(), 95);
	file.close();
	if (file.fail()) { // no room, or the folder cannot be written to
		std::filesystem::remove(path, error);
		return {};
	}
	return path;
}

} // namespace Libs::Share
