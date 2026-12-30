#include "loader/selfImage.h"

#include <algorithm>
#include <cstring>

namespace Loader {
namespace {

using Bytes = SelfImage::Bytes;

constexpr uint16_t kMostHeaders = 64; // parts of the file, program headers

// SelfSegment::type. A part with kHasBytes holds those of the program header whose number is in bits 20 to 31.
constexpr uint64_t kEncrypted = 0x2, kCompressed = 0x8, kHasBytes = 0x800;

std::optional<Bytes> Slice(Bytes from, uint64_t at, uint64_t size) {
	if (at > from.size() || size > from.size() - at) return std::nullopt;
	return from.subspan(at, size);
}
template <class T>
bool ReadTable(Bytes from, uint64_t at, size_t count, T* out) { // (memcpy: a table may lie at any address)
	const auto bytes = Slice(from, at, count * sizeof(T));
	if (bytes && count != 0) std::memcpy(out, bytes->data(), bytes->size());
	return bytes.has_value();
}

bool IsSelf(const SelfHeader& self) {
	constexpr uint8_t kMagics[2][4] = {{0x4f, 0x15, 0x3d, 0x1d}, {0x54, 0x14, 0xf5, 0xee}};
	return std::any_of(std::begin(kMagics), std::end(kMagics), [&](const auto& magic) { return std::memcmp(self.ident, magic, sizeof(magic)) == 0; });
}

std::string CheckHeader(const Elf64_Ehdr& h) {
	constexpr uint8_t kIdent[] = {0x7f, 'E', 'L', 'F', ELFCLASS64, ELFDATA2LSB, EV_CURRENT, ELFOSABI_FREEBSD, 2 /* the PS5's form */};
	if (std::memcmp(h.e_ident, kIdent, sizeof(kIdent)) != 0) return "it holds no PS5 module";
	if (h.e_type != ET_DYNAMIC || h.e_machine != EM_X86_64 || h.e_version != EV_CURRENT) return "it holds no module for this processor";
	if (h.e_phentsize != sizeof(Elf64_Phdr) || h.e_phnum == 0 || h.e_phnum > kMostHeaders) return "its program headers have another form";
	return {};
}

std::string Read(Bytes file, SelfImage* out) {
	SelfHeader self {};
	if (!ReadTable(file, 0, 1, &self)) return "the file is too short";
	if (!IsSelf(self)) return "it is no SELF file";
	if (self.segments_num > kMostHeaders) return "it has too many parts";
	std::vector<SelfSegment> parts(self.segments_num);
	if (!ReadTable(file, sizeof(SelfHeader), parts.size(), parts.data())) return "the file ends in its headers";
	// Before anything else is read: in an encrypted file nothing below means anything.
	if (std::any_of(parts.begin(), parts.end(), [](const auto& p) { return (p.type & kHasBytes) != 0 && (p.type & kEncrypted) != 0; })) {
		out->encrypted = true;
		return "it is still encrypted";
	}
	if (self.file_size > file.size()) return "it is cut short";

	const uint64_t module = sizeof(SelfHeader) + parts.size() * sizeof(SelfSegment);
	if (!ReadTable(file, module, 1, &out->header)) return "the file ends in its headers";
	if (std::string wrong = CheckHeader(out->header); !wrong.empty()) return wrong;
	out->programs.resize(out->header.e_phnum);
	if (!ReadTable(file.subspan(module), out->header.e_phoff, out->programs.size(), out->programs.data())) return "the file ends in its program headers";

	out->contents.resize(out->programs.size());
	for (const auto& part: parts) {
		if ((part.type & kHasBytes) == 0) continue;
		const uint64_t of = (part.type >> 20u) & 0xfffu;
		if (of >= out->contents.size() || out->contents[of]) return "a part of the file belongs to no program header, or to one that has its own";
		if ((part.type & kCompressed) != 0 || part.compressed_size != part.decompressed_size) return "a segment is compressed";
		out->contents[of] = Slice(file, part.offset, part.decompressed_size);
		if (!out->contents[of]) return "the file ends in a segment";
	}
	for (size_t i = 0; i < out->programs.size(); i++) {
		const auto& p = out->programs[i];
		if (IsLoaded(p) && (out->contents[i] ? out->contents[i]->size() : 0) != p.p_filesz) return "a segment is not in the file as its header says";
	}
	return {};
}

} // namespace

SelfImage ReadSelf(Bytes file) {
	SelfImage image;
	image.error = Read(file, &image);
	return image;
}

} // namespace Loader
