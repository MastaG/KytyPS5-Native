#include "link_service/smallPicture.h"

#include "link_service/bc7.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>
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
#define STBI_ONLY_JPEG // (for Unpack: a title's own is given to it only when it begins as a PNG does)
#define STBI_ONLY_TGA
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

constexpr int     JPEG_QUALITY = 90;
constexpr uint8_t OPAQUE       = 254; // from this alpha on nothing is clear: BC7 has no 255 in some blocks
constexpr uint8_t SEEN         = 17;  // and from this on there is something to see

// One by its rows of four bytes for each pixel: a PNG is unpacked whole, of BC7 four rows at a time, so the packed ones are all that is kept of it.
class Rows {
public:
	PictureSize                               size;
	std::unique_ptr<stbi_uc, void (*)(void*)> pixels {nullptr, stbi_image_free};
	const uint8_t*                            whole = nullptr; // or somebody else's
	std::vector<uint8_t>                      blocks;          // when there are neither

	const uint8_t* At(uint32_t y) { // until the next call
		if (const uint8_t* const all = pixels != nullptr ? pixels.get() : whole; all != nullptr) {
			return all + size_t {y} * size.width * 4;
		}
		const size_t across = (size_t {size.width} + 3) / 4, row_bytes = across * 16;
		if (m_four.empty() || y / 4 != m_at) {
			m_at = y / 4;
			m_four.resize(row_bytes * 4);
			for (size_t x = 0; x < across; x++) {
				UnpackBc7(std::span(blocks).subspan((m_at * across + x) * BC7_BLOCK_BYTES).first<BC7_BLOCK_BYTES>(), &m_four[x * 16], row_bytes);
			}
		}
		return &m_four[y % 4 * row_bytes];
	}

private:
	std::vector<uint8_t> m_four;
	size_t               m_at = 0;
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

// As many bytes as there are, and no more than there is room for.
size_t Fill(std::span<uint8_t> into, const PictureBytes& own) {
	size_t there = 0;
	for (size_t got = 1; got != 0 && there < into.size(); there += got) {
		got = own(into.data() + there, into.size() - there);
	}
	return there;
}

bool IsWithin(PictureSize size, std::string& why) {
	if (size.width == 0 || size.height == 0 || size.width > MOST_PICTURE.width || size.height > MOST_PICTURE.height) {
		why = "a picture of " + std::to_string(size.width) + "x" + std::to_string(size.height);
		return false;
	}
	return true;
}

// The first 33 bytes of a PNG say how large it is and how its colours are kept, before any of it is unpacked.
constexpr size_t PNG_HEAD = 33;
bool UnpackPng(std::span<const uint8_t> head, const PictureBytes& own, Rows& out, std::string& why) {
	constexpr std::array<uint8_t, 16> PNG {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
	const auto                        number = [&](size_t at) { return uint32_t {head[at]} << 24u | uint32_t {head[at + 1]} << 16u | uint32_t {head[at + 2]} << 8u | head[at + 3]; };
	if (head.size() < PNG_HEAD || !std::equal(PNG.begin(), PNG.end(), head.begin())) {
		why = "neither PNG nor DDS";
		return false;
	}
	if (!IsWithin({number(16), number(20)}, why)) {
		return false;
	}
	if (head[24] > 8) {
		why = "a PNG of " + std::to_string(head[24]) + " bits for each colour";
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
	if (out.pixels == nullptr) {
		why = "a damaged PNG";
	}
	return out.pixels != nullptr;
}

// A DDS file: "DDS ", DDS_HEADER and DDS_HEADER_DXT10, 37 numbers with the lowest byte first, and then the blocks. What the first ones say of what else is in it (flags, pitch) is wrong in
// many files, and does not count.
constexpr size_t DDS_HEAD = 148;

bool IsDds(std::span<const uint8_t> head) {
	return head.size() >= 4 && std::memcmp(head.data(), "DDS ", 4) == 0;
}

bool ReadDds(std::span<const uint8_t> head, const PictureBytes& own, Rows& out, std::string& why) {
	const auto number = [&](size_t index) { return uint32_t {head[index * 4]} | uint32_t {head[index * 4 + 1]} << 8u | uint32_t {head[index * 4 + 2]} << 16u | uint32_t {head[index * 4 + 3]} << 24u; };
	constexpr uint32_t FOURCC = 4, DX10 = 0x30315844;
	if (head.size() < DDS_HEAD || number(1) != 124 || number(19) != 32 || (number(20) & FOURCC) == 0 || number(21) != DX10) {
		why = "a DDS without a DX10 header";
		return false;
	}
	const uint32_t height = number(3), width = number(4), depth = number(6), levels = number(7), sides = number(28);
	const uint32_t format = number(32), dimension = number(33), kind = number(34), layers = number(35), alpha = number(36) & 7u;
	if (format != 98 && format != 99) { // BC7_UNORM, BC7_UNORM_SRGB: the same bytes
		why = "a DDS of format " + std::to_string(format) + ", which is not BC7";
		return false;
	}
	if (dimension != 3 || depth > 1 || levels > 1 || sides != 0 || kind != 0 || layers != 1) {
		why = "a DDS with more in it than one flat picture";
		return false;
	}
	if (alpha == 2 || alpha > 3) { // (0: not said, 1: straight, 3: nothing is clear)
		why = "a DDS with colours that are not kept beside their alpha";
		return false;
	}
	if (!IsWithin({width, height}, why)) {
		return false;
	}
	out.size = {width, height};
	out.blocks.resize((size_t {width} + 3) / 4 * ((size_t {height} + 3) / 4) * BC7_BLOCK_BYTES); // (8 MB at most)
	uint8_t more = 0;
	if (Fill(out.blocks, own) != out.blocks.size() || own(&more, 1) != 0) {
		why = "a DDS of another length than its size asks for";
		return false;
	}
	return true;
}

bool Read(const PictureBytes& own, Rows& out, std::string& why) {
	std::array<uint8_t, DDS_HEAD> head;
	size_t                        there = Fill(std::span(head).first<PNG_HEAD>(), own);
	if (!IsDds(std::span(head).first(there))) {
		return UnpackPng(std::span(head).first(there), own, out, why);
	}
	there += there == PNG_HEAD ? Fill(std::span(head).subspan<PNG_HEAD>(), own) : 0;
	return ReadDds(std::span(head).first(there), own, out, why);
}

// Each pixel is the average of all that it takes the place of, by how much of them it has; a clear one counts for no colour.
struct Alpha {
	uint8_t least = 255, most = 0;
};
Alpha Shrink(Rows& own, PictureSize to, std::vector<uint8_t>& out) {
	struct Share {
		uint32_t at;
		float    by;
	};
	const auto shares = [](uint32_t size, uint32_t count) { // for each of `count` places: which it covers
		std::vector<std::vector<Share>> all(count);
		for (uint32_t i = 0; i < count; i++) {
			const double begin = static_cast<double>(i) * size / count, end = static_cast<double>(i + 1) * size / count;
			for (auto at = static_cast<uint32_t>(begin); at < size && static_cast<double>(at) < end; at++) {
				const double by = std::min(end, static_cast<double>(at) + 1.0) - std::max(begin, static_cast<double>(at));
				if (by > 1e-6) {
					all[i].push_back({at, static_cast<float>(by * count / size)});
				}
			}
		}
		return all;
	};
	const auto across = shares(own.size.width, to.width), down = shares(own.size.height, to.height);
	std::vector<float> line(size_t {to.width} * 4);
	Alpha              alpha;
	out.resize(size_t {to.width} * to.height * 4);
	for (uint32_t y = 0; y < to.height; y++) {
		std::fill(line.begin(), line.end(), 0.0f);
		for (const auto& [row_at, row_by]: down[y]) {
			const uint8_t* row = own.At(row_at);
			for (uint32_t x = 0; x < to.width; x++) {
				float* sum = &line[size_t {x} * 4];
				for (const auto& [at, by]: across[x]) {
					const uint8_t* p = row + size_t {at} * 4;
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
			alpha  = {std::min(alpha.least, to_[3]), std::max(alpha.most, to_[3])};
		}
	}
	return alpha;
}

void Append(void* context, void* data, int size) {
	auto&       out   = *static_cast<std::vector<uint8_t>*>(context);
	const auto* bytes = static_cast<const uint8_t*>(data);
	out.insert(out.end(), bytes, bytes + size);
}

bool MakeSmallOf(Rows& rows, PictureSize within, Is what, bool jpeg, size_t most_bytes, SmallPicture& out, std::string& why) {
	while (true) {
		std::vector<uint8_t> pixels;
		out.size         = Inside(rows.size, within);
		const auto alpha = Shrink(rows, out.size, pixels);
		if (what == Is::Layer && alpha.most < SEEN) {
			return false;
		}
		const bool opaque = alpha.least >= OPAQUE;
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
			why = "no memory for it";
			return false;
		}
		if (out.bytes.size() <= most_bytes) {
			return true;
		}
		if (width < 16 || height < 16) {
			why = "it does not become small enough";
			return false;
		}
		within = {out.size.width * 3 / 4, out.size.height * 3 / 4};
	}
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

bool MakeSmall(const PictureBytes& own, PictureSize within, Is what, bool jpeg, size_t most_bytes, SmallPicture& out, std::string& why) {
	Rows rows;
	why.clear();
	if (!Read(own, rows, why)) {
		return false;
	}
	return MakeSmallOf(rows, within, what, jpeg, most_bytes, out, why);
}

bool MakeSmall(const WholePicture& own, PictureSize within, Is what, bool jpeg, size_t most_bytes, SmallPicture& out, std::string& why) {
	why.clear();
	Rows rows;
	rows.size  = own.size;
	rows.whole = own.rgba.data();
	return MakeSmallOf(rows, within, what, jpeg, most_bytes, out, why);
}

WholePicture Resized(const WholePicture& own, PictureSize to) {
	WholePicture out {.size = to};
	Rows         rows;
	rows.size  = own.size;
	rows.whole = own.rgba.data();
	(void)Shrink(rows, to, out.rgba);
	return out;
}

bool Unpack(const PictureBytes& own, WholePicture& out, std::string& why) {
	why.clear();
	std::vector<uint8_t> packed;
	for (size_t got = 1; got != 0;) {
		const size_t there = packed.size();
		if (there > MOST_PICTURE_BYTES) {
			why = "too many bytes";
			return false;
		}
		packed.resize(there + (size_t {1} << 20u));
		got = own(packed.data() + there, packed.size() - there);
		packed.resize(there + got);
	}
	int width = 0, height = 0, channels = 0;
	if (stbi_info_from_memory(packed.data(), static_cast<int>(packed.size()), &width, &height, &channels) == 0) {
		why = "neither PNG nor JPEG nor TGA";
		return false;
	}
	out.size = {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
	if (!IsWithin(out.size, why)) {
		return false;
	}
	t_room = 0;
	const std::unique_ptr<stbi_uc, void (*)(void*)> pixels(stbi_load_from_memory(packed.data(), static_cast<int>(packed.size()), &width, &height, &channels, 4), stbi_image_free);
	if (pixels == nullptr || out.size != PictureSize {static_cast<uint32_t>(width), static_cast<uint32_t>(height)}) {
		why = "a damaged picture";
		return false;
	}
	out.rgba.assign(pixels.get(), pixels.get() + size_t {out.size.width} * out.size.height * 4);
	return true;
}

} // namespace Libs::LinkService
