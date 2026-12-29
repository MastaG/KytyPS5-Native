#include "link_service/smallPicture.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <span>

namespace {

// What unpacking may have at once: twice the largest picture, and what was packed. A file that says less of itself than there is in it gets no more than that.
constexpr size_t MOST_ROOM = size_t {3} * Libs::LinkService::MOST_PICTURE.width * Libs::LinkService::MOST_PICTURE.height * 4;
thread_local size_t t_room = 0; // that is taken

struct alignas(std::max_align_t) Piece {
	size_t size = 0;
};
void* Take(size_t size) {
	if (size > MOST_ROOM || t_room + size > MOST_ROOM) {
		return nullptr;
	}
	auto* piece = static_cast<Piece*>(std::malloc(sizeof(Piece) + size));
	if (piece == nullptr) {
		return nullptr;
	}
	piece->size = size;
	t_room += size;
	return piece + 1;
}
void GiveBack(void* at) {
	if (at != nullptr) {
		auto* piece = static_cast<Piece*>(at) - 1;
		t_room -= piece->size;
		std::free(piece);
	}
}
void* TakeAnew(void* at, size_t size) {
	if (at == nullptr) {
		return Take(size);
	}
	auto*        piece  = static_cast<Piece*>(at) - 1;
	const size_t others = t_room - piece->size;
	if (size > MOST_ROOM || others + size > MOST_ROOM) {
		return nullptr;
	}
	auto* now = static_cast<Piece*>(std::realloc(piece, sizeof(Piece) + size)); // (large ones are moved by the system without a copy)
	if (now == nullptr) {
		return nullptr;
	}
	now->size = size;
	t_room    = others + size;
	return now + 1;
}

} // namespace

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_FAILURE_STRINGS
#define STBI_MALLOC(size) Take(size)
#define STBI_REALLOC(at, size) TakeAnew(at, size)
#define STBI_FREE(at) GiveBack(at)
#define STBI_MAX_DIMENSIONS 8192
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#define STBIWDEF static inline
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

namespace Libs::LinkService {

namespace {

constexpr int JPEG_QUALITY = 90;

struct Unpacked {
	std::unique_ptr<stbi_uc, void (*)(void*)> pixels {nullptr, stbi_image_free}; // four bytes each
	PictureSize                               size;
};

struct Reading {
	const PictureBytes& own;
	size_t              read = 0;
	bool                end  = false;
};
int ReadSome(void* user, char* data, int size) {
	auto&  r   = *static_cast<Reading*>(user);
	size_t all = 0;
	while (!r.end && all < static_cast<size_t>(size)) {
		const size_t got = r.read < MOST_PICTURE_BYTES ? r.own(reinterpret_cast<uint8_t*>(data) + all, std::min(static_cast<size_t>(size) - all, MOST_PICTURE_BYTES - r.read)) : 0;
		r.end = got == 0;
		r.read += got;
		all += got;
	}
	return static_cast<int>(all);
}
void SkipSome(void* user, int size) {
	std::array<char, 4096> none;
	while (size > 0 && !static_cast<Reading*>(user)->end) {
		size -= ReadSome(user, none.data(), std::min(size, static_cast<int>(none.size())));
	}
}
int IsAtEnd(void* user) {
	return static_cast<Reading*>(user)->end ? 1 : 0;
}

// The first 33 bytes of a PNG say how large it is and how its colours are kept, before any of it is unpacked.
bool IsWithin(std::span<const uint8_t> head) {
	constexpr std::array<uint8_t, 16> PNG {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
	const auto                        number = [&](size_t at) { return uint32_t {head[at]} << 24u | uint32_t {head[at + 1]} << 16u | uint32_t {head[at + 2]} << 8u | head[at + 3]; };
	if (head.size() < 33 || !std::equal(PNG.begin(), PNG.end(), head.begin())) {
		return false;
	}
	const uint32_t width = number(16), height = number(20);
	return width != 0 && height != 0 && width <= MOST_PICTURE.width && height <= MOST_PICTURE.height && head[24] <= 8;
}

bool Unpack(const PictureBytes& own, Unpacked& out) {
	std::array<uint8_t, 33> head;
	size_t                  there = 0;
	for (size_t got = 1; got != 0 && there < head.size(); there += got) {
		got = own(head.data() + there, head.size() - there);
	}
	if (!IsWithin(std::span(head).first(there))) {
		return false;
	}
	size_t             given = 0;
	const PictureBytes whole = [&](uint8_t* into, size_t size) {
		if (given == head.size()) {
			return own(into, size);
		}
		const size_t some = std::min(size, head.size() - given);
		std::memcpy(into, head.data() + given, some);
		given += some;
		return some;
	};
	Reading                 reading {whole};
	const stbi_io_callbacks calls {ReadSome, SkipSome, IsAtEnd};
	int                     width = 0, height = 0, channels = 0;
	t_room = 0;
	out.pixels.reset(stbi_load_from_callbacks(&calls, &reading, &width, &height, &channels, 4));
	out.size = {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
	return out.pixels != nullptr;
}

struct Part {
	uint32_t x = 0, y = 0;
	PictureSize size;
};

// What is not clear, with a margin of a hundredth; none when it is spread over the picture. The same rule by which the Decky plugin makes a logo for Steam (shortcuts.ts, logoOf).
std::optional<Part> LogoIn(const Unpacked& own) {
	uint32_t left = own.size.width, top = own.size.height, right = 0, bottom = 0; // right and bottom: the first beyond it
	for (uint32_t y = 0; y < own.size.height; y++) {
		const stbi_uc* row = own.pixels.get() + size_t {y} * own.size.width * 4;
		for (uint32_t x = 0; x < own.size.width; x++) {
			if (row[size_t {x} * 4 + 3] > 16) {
				left   = std::min(left, x);
				right  = std::max(right, x + 1);
				top    = std::min(top, y);
				bottom = y + 1;
			}
		}
	}
	if (right <= left) {
		return std::nullopt;
	}
	const double w = static_cast<double>(right - left) / own.size.width, h = static_cast<double>(bottom - top) / own.size.height;
	if (w * h > 0.25 || w > 0.7 || h > 0.5 || w < 0.05) {
		return std::nullopt;
	}
	const uint32_t margin = own.size.width / 96;
	left                  = left > margin ? left - margin : 0;
	top                   = top > margin ? top - margin : 0;
	right                 = std::min(right + margin, own.size.width);
	bottom                = std::min(bottom + margin, own.size.height);
	return Part {left, top, {right - left, bottom - top}};
}

// Each pixel is the average of all that it takes the place of, by how much of them it has; a clear one counts for no colour. Gives whether nothing is clear.
bool Shrink(const Unpacked& own, const Part& part, PictureSize to, std::vector<uint8_t>& out) {
	struct Share {
		uint32_t at;
		float    by;
	};
	const auto shares = [](uint32_t from, uint32_t size, uint32_t count) { // for each of `count` places: which it covers
		std::vector<std::vector<Share>> all(count);
		for (uint32_t i = 0; i < count; i++) {
			const double begin = static_cast<double>(i) * size / count, end = static_cast<double>(i + 1) * size / count;
			for (auto at = static_cast<uint32_t>(begin); at < size && static_cast<double>(at) < end; at++) {
				const double by = std::min(end, static_cast<double>(at) + 1.0) - std::max(begin, static_cast<double>(at));
				if (by > 1e-6) {
					all[i].push_back({from + at, static_cast<float>(by * count / size)});
				}
			}
		}
		return all;
	};
	const auto across = shares(part.x, part.size.width, to.width), down = shares(part.y, part.size.height, to.height);
	std::vector<float> line(size_t {to.width} * 4);
	bool               opaque = true;
	out.resize(size_t {to.width} * to.height * 4);
	for (uint32_t y = 0; y < to.height; y++) {
		std::fill(line.begin(), line.end(), 0.0f);
		for (const auto& [row_at, row_by]: down[y]) {
			const stbi_uc* row = own.pixels.get() + size_t {row_at} * own.size.width * 4;
			for (uint32_t x = 0; x < to.width; x++) {
				float* sum = &line[size_t {x} * 4];
				for (const auto& [at, by]: across[x]) {
					const stbi_uc* p = row + size_t {at} * 4;
					const float    a = by * row_by * static_cast<float>(p[3]);
					sum[0] += a * static_cast<float>(p[0]);
					sum[1] += a * static_cast<float>(p[1]);
					sum[2] += a * static_cast<float>(p[2]);
					sum[3] += a;
				}
			}
		}
		for (uint32_t x = 0; x < to.width; x++) {
			const float* sum = &line[size_t {x} * 4];
			uint8_t*     to_ = &out[(size_t {y} * to.width + x) * 4];
			for (int c = 0; c < 3; c++) {
				to_[c] = sum[3] > 0.0f ? static_cast<uint8_t>(std::min(sum[c] / sum[3] + 0.5f, 255.0f)) : 0;
			}
			to_[3] = static_cast<uint8_t>(std::min(sum[3] + 0.5f, 255.0f));
			opaque = opaque && to_[3] == 255;
		}
	}
	return opaque;
}

void Append(void* context, void* data, int size) {
	auto&       out   = *static_cast<std::vector<uint8_t>*>(context);
	const auto* bytes = static_cast<const uint8_t*>(data);
	out.insert(out.end(), bytes, bytes + size);
}

} // namespace

PictureSize Inside(PictureSize own, PictureSize within) {
	if (own.width <= within.width && own.height <= within.height) {
		return own;
	}
	const bool by_width = uint64_t {own.width} * within.height >= uint64_t {own.height} * within.width;
	const auto other    = [](uint32_t side, uint32_t to, uint32_t from) { return std::max<uint32_t>(1, static_cast<uint32_t>((uint64_t {side} * to + from / 2) / from)); };
	return by_width ? PictureSize {within.width, std::min(other(own.height, within.width, own.width), within.height)}
	                : PictureSize {std::min(other(own.width, within.height, own.height), within.width), within.height};
}

bool MakeSmall(const PictureBytes& own, PictureSize within, Kept kept, bool jpeg, size_t most_bytes, SmallPicture& out) {
	Unpacked whole;
	if (!Unpack(own, whole)) {
		return false;
	}
	Part part {.size = whole.size};
	if (kept == Kept::Logo) {
		const auto logo = LogoIn(whole);
		if (!logo) {
			return false;
		}
		part = *logo;
	}
	while (true) {
		std::vector<uint8_t> pixels;
		out.size          = Inside(part.size, within);
		const bool opaque = Shrink(whole, part, out.size, pixels);
		const int  width = static_cast<int>(out.size.width), height = static_cast<int>(out.size.height);
		if (opaque) { // (without what says so for each pixel it is a quarter less)
			for (size_t i = 0; i < pixels.size() / 4; i++) {
				std::memmove(&pixels[i * 3], &pixels[i * 4], 3);
			}
		}
		const int channels = opaque ? 3 : 4;
		out.jpeg           = jpeg && opaque;
		out.bytes.clear();
		const bool made = out.jpeg ? stbi_write_jpg_to_func(Append, &out.bytes, width, height, channels, pixels.data(), JPEG_QUALITY) != 0
		                           : stbi_write_png_to_func(Append, &out.bytes, width, height, channels, pixels.data(), width * channels) != 0;
		if (!made || out.bytes.empty()) {
			return false;
		}
		if (out.bytes.size() <= most_bytes) {
			return true;
		}
		if (width < 16 || height < 16) {
			return false;
		}
		within = {out.size.width * 3 / 4, out.size.height * 3 / 4};
	}
}

} // namespace Libs::LinkService
