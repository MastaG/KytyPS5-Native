#include "common/archive.h"
#include "common/pkgArchive.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

constexpr uint64_t kOuterBlock = 0x10000;
constexpr uint64_t kMountSize  = 0x40000;

void PutLe(std::vector<uint8_t> &b, size_t off, uint64_t value, size_t size) {
	for (size_t i = 0; i < size; i++) {
		b[off + i] = static_cast<uint8_t>(value >> (8 * i));
	}
}

void PutBe32(std::vector<uint8_t> &b, size_t off, uint32_t value) {
	b[off + 0] = static_cast<uint8_t>(value >> 24);
	b[off + 1] = static_cast<uint8_t>(value >> 16);
	b[off + 2] = static_cast<uint8_t>(value >> 8);
	b[off + 3] = static_cast<uint8_t>(value);
}

size_t PutDirent(std::vector<uint8_t> &b, size_t off, uint32_t ino, int32_t type,
                 const std::string &name) {
	const auto nlen = static_cast<int32_t>(name.size());
	const auto esz  = ((nlen + 17 + 7) / 8) * 8;
	PutLe(b, off + 0, ino, 4);
	PutLe(b, off + 4, static_cast<uint32_t>(type), 4);
	PutLe(b, off + 8, static_cast<uint32_t>(nlen), 4);
	PutLe(b, off + 12, static_cast<uint32_t>(esz), 4);
	std::memcpy(b.data() + off + 16, name.data(), name.size());
	return off + static_cast<size_t>(esz);
}

void PutNapsCblock(std::vector<uint8_t> &b, size_t off, uint64_t value) {
	for (size_t i = 0; i < 8; i++) {
		b[off + i] = static_cast<uint8_t>(value >> (8 * i));
	}
	b[off + 8] = 0;
}

std::vector<uint8_t> BuildInnerImage(const std::string &file_content,
                                     uint64_t image_size = kMountSize,
                                     uint64_t file_offset = 0x30100) {
	std::vector<uint8_t> image(image_size, 0);

	// Inner PFS superblock (block 0): PPR direct offsets mode, inodes at block 1.
	PutLe(image, 0x00, 2, 8);
	PutLe(image, 0x08, 20130315, 8);
	PutLe(image, 0x1c, 0x18, 2);
	PutLe(image, 0x20, kOuterBlock, 4);
	PutLe(image, 0x30, 3, 8);
	PutLe(image, 0x38, 4, 8);
	PutLe(image, 0x40, 1, 8);
	PutLe(image, 0xd8, 1, 8);

	// PPR inodes (0xA8 bytes each): root dir, Runtime dir, file.
	const auto put_inode = [&](size_t off, uint16_t mode, uint64_t size, uint64_t data_offset) {
		PutLe(image, off + 0x00, mode, 2);
		PutLe(image, off + 0x08, size, 8);
		PutLe(image, off + 0x60, data_offset, 8);
	};
	put_inode(0x10000 + 0 * 0xa8, 0x416d, 0x1000, 0x20000);
	put_inode(0x10000 + 1 * 0xa8, 0x416d, 0x1000, 0x30000);
	put_inode(0x10000 + 2 * 0xa8, 0x816d, file_content.size(), file_offset);

	auto pos = PutDirent(image, 0x20000, 1, 3, "Runtime");
	(void) pos;
	PutDirent(image, 0x30000, 2, 2, "PackageDefinition.txt");
	if (!file_content.empty()) {
		std::memcpy(image.data() + file_offset, file_content.data(), file_content.size());
	}
	return image;
}

std::vector<uint8_t> BuildNaps(uint64_t image_size = kMountSize, uint32_t span_count = 1) {
	// `span_count` raw stored spans covering the inner image, back to back in pfs_image.dat.
	const uint64_t span_size  = image_size / span_count;
	const uint64_t num_ublocks = (image_size + 0x3ffff) / 0x40000;
	const uint64_t u2c_count   = (num_ublocks + 8) >> 3;
	const uint64_t cbi_count   = static_cast<uint64_t>(span_count) + 2;
	const uint64_t fidx_start  = 16;
	const uint64_t u2c_pos     = fidx_start + 2 * 6;
	const uint64_t cbi_pos     = (u2c_pos + u2c_count * 10 + 7) & ~7ULL;
	const uint64_t total       = (cbi_pos + cbi_count * 9 + 7) & ~7ULL;
	std::vector<uint8_t> b(static_cast<size_t>(total), 0);
	const uint64_t w0 = 1ULL | (2ULL << 24) | (num_ublocks << 32); // files=2, Kraken
	const uint64_t w1 = static_cast<uint64_t>(span_count) << 24;  // outer=0, cbi=span_count+2
	PutLe(b, 0, w0, 8);
	PutLe(b, 8, w1, 8);
	// fidx: offset 0 and offset image_size.
	PutLe(b, fidx_start, 0, 5);
	b[fidx_start + 5] = 0;
	PutLe(b, fidx_start + 6, image_size, 5);
	b[fidx_start + 11] = 0;
	// u2c: base 0, first delta 2 (covers run-base and the first span entry).
	b[u2c_pos + 0] = 0;
	b[u2c_pos + 1] = 0;
	b[u2c_pos + 2] = 0;
	b[u2c_pos + 3] = 2;
	const uint32_t first_chunk_m1 =
	    static_cast<uint32_t>(std::min<uint64_t>(span_size, 0x20000) - 1);
	const auto put_cblock = [&](uint64_t index, uint32_t coff_mod, uint32_t uoff_start,
	                            bool run, bool terminal, uint32_t clen_m1) {
		uint64_t value = 0;
		if (run) {
			value = 1ULL << 18;
		} else {
			value = coff_mod & 0x3ffffu;
			if (terminal) {
				value |= 1ULL << 19;
			}
			value |= static_cast<uint64_t>(uoff_start & 0x3ffffu) << 20;
			value |= static_cast<uint64_t>(clen_m1 & 0x1ffffu) << 38;
		}
		PutNapsCblock(b, static_cast<size_t>(cbi_pos + index * 9), value);
	};
	put_cblock(0, 0, 0, true, false, 0);
	for (uint32_t i = 0; i < span_count; i++) {
		const uint32_t pos = static_cast<uint32_t>((i * span_size) & 0x3ffffu);
		put_cblock(1 + i, pos, pos, false, false, first_chunk_m1);
	}
	const uint32_t end_pos = static_cast<uint32_t>((span_count * span_size) & 0x3ffffu);
	put_cblock(1 + span_count, end_pos, end_pos, false, true, first_chunk_m1);
	return b;
}

std::vector<uint8_t> BuildCnt(const std::string &param) {
	const std::string names("\0param.json\0", 12);
	const size_t      table_off = 0x60;
	const size_t      names_off = table_off + 2 * 0x20;
	const size_t      param_off = names_off + names.size();
	std::vector<uint8_t> b(param_off + param.size(), 0);
	b[0] = 0x7f;
	b[1] = 'C';
	b[2] = 'N';
	b[3] = 'T';
	PutBe32(b, 0x10, 2);
	PutBe32(b, 0x18, static_cast<uint32_t>(table_off));
	// Entry 0: ENTRY_NAMES (0x0200).
	PutBe32(b, table_off + 0x00, 0x0200);
	PutBe32(b, table_off + 0x10, static_cast<uint32_t>(names_off));
	PutBe32(b, table_off + 0x14, static_cast<uint32_t>(names.size()));
	// Entry 1: param.json (0x2000).
	PutBe32(b, table_off + 0x20 + 0x00, 0x2000);
	PutBe32(b, table_off + 0x20 + 0x04, 1);
	PutBe32(b, table_off + 0x20 + 0x10, static_cast<uint32_t>(param_off));
	PutBe32(b, table_off + 0x20 + 0x14, static_cast<uint32_t>(param.size()));
	std::memcpy(b.data() + names_off, names.data(), names.size());
	std::memcpy(b.data() + param_off, param.data(), param.size());
	return b;
}

std::vector<uint8_t> BuildPackage(const std::string &inner_content,
                                  const std::string &param,
                                  uint64_t image_size = kMountSize,
                                  uint64_t file_offset = 0x30100,
                                  uint32_t span_count = 1) {
	const auto inner = BuildInnerImage(inner_content, image_size, file_offset);
	const auto naps  = BuildNaps(image_size, span_count);
	const auto cnt   = BuildCnt(param);
	const auto pfs_off = kOuterBlock;
	const auto inner_blocks = (image_size + kOuterBlock - 1) / kOuterBlock;
	const auto naps_block = 3 + inner_blocks;
	const auto naps_blocks = (naps.size() + kOuterBlock - 1) / kOuterBlock;
	const auto pfs_size = (naps_block + naps_blocks) * kOuterBlock;
	const auto cnt_off  = pfs_off + pfs_size;
	std::vector<uint8_t> b(cnt_off + cnt.size(), 0);

	// FIH header.
	b[0] = 0x7f;
	b[1] = 'F';
	b[2] = 'I';
	b[3] = 'H';
	b[5] = 0x00;
	PutLe(b, 0x10, pfs_off, 8);
	PutLe(b, 0x18, pfs_size, 8);
	PutLe(b, 0x20, pfs_off, 8);
	PutLe(b, 0x58, cnt_off, 8);

	// Outer superblock at outer block 0: plaintext/no-auth, signed 32-bit inodes.
	PutLe(b, pfs_off + 0x00, 2, 8);
	PutLe(b, pfs_off + 0x08, 20130315, 8);
	PutLe(b, pfs_off + 0x1c, 0x0d, 2);
	PutLe(b, pfs_off + 0x20, kOuterBlock, 4);
	PutLe(b, pfs_off + 0x30, 3, 8);
	PutLe(b, pfs_off + 0x40, 1, 8);
	PutLe(b, pfs_off + 0xd8, 1, 8);
	std::memcpy(b.data() + pfs_off + 0x370, "PPRPLAIN-NOAUTH!", 16);

	// Outer S32 inodes at block 1.
	const auto put_outer_inode = [&](size_t off, uint16_t mode, uint64_t size, uint32_t block) {
		PutLe(b, off + 0x00, mode, 2);
		PutLe(b, off + 0x08, size, 8);
		PutLe(b, off + 0x60, 1, 4);
		PutLe(b, off + 0x84, block, 4);
	};
	const auto inodes = pfs_off + kOuterBlock;
	put_outer_inode(inodes + 0 * 0x2c8, 0x416d, kOuterBlock, 2);
	put_outer_inode(inodes + 1 * 0x2c8, 0x816d, inner.size(), 3);
	put_outer_inode(inodes + 2 * 0x2c8, 0x816d, naps.size(),
	                static_cast<uint32_t>(naps_block));

	// Outer root directory at block 2.
	auto dpos = PutDirent(b, pfs_off + 2 * kOuterBlock, 1, 2, "pfs_image.dat");
	PutDirent(b, dpos, 2, 2, "naps_pkg_layout.dat");

	std::memcpy(b.data() + pfs_off + 3 * kOuterBlock, inner.data(), inner.size());
	std::memcpy(b.data() + pfs_off + naps_block * kOuterBlock, naps.data(), naps.size());
	std::memcpy(b.data() + cnt_off, cnt.data(), cnt.size());
	return b;
}

class TempFile {
public:
	explicit TempFile(const std::string &extension) {
		const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
		m_path = std::filesystem::temp_directory_path() /
		         ("kyty_pkg_test_" + std::to_string(stamp) + extension);
	}
	~TempFile() {
		std::error_code ec;
		std::filesystem::remove(m_path, ec);
	}
	void Write(const std::vector<uint8_t> &data) const {
		std::ofstream out(m_path, std::ios::binary | std::ios::trunc);
		out.write(reinterpret_cast<const char *>(data.data()),
		          static_cast<std::streamsize>(data.size()));
	}
	const std::filesystem::path &Path() const { return m_path; }

private:
	std::filesystem::path m_path;
};

TEST(PkgArchive, ReadsInnerFilesAndResolvesCaseInsensitively) {
	const std::string content = "case-insensitive pkg fixture\n";
	TempFile file(".pkg");
	file.Write(BuildPackage(content, R"({"titleId":"PKGT00001"})"));

	auto pkg = Common::PkgArchive::Open(file.Path());
	ASSERT_NE(pkg, nullptr);

	const auto exact = pkg->Find("Runtime/PackageDefinition.txt");
	ASSERT_TRUE(exact.has_value());
	EXPECT_TRUE(exact->is_file);
	EXPECT_EQ(exact->size, content.size());

	const auto folded = pkg->Find("runtime/packagedefinition.txt");
	ASSERT_TRUE(folded.has_value());
	EXPECT_EQ(folded->id, exact->id);

	std::string bytes(content.size(), '\0');
	EXPECT_EQ(pkg->Read(folded->id, 0, static_cast<uint32_t>(bytes.size()), bytes.data()),
	          content.size());
	EXPECT_EQ(bytes, content);

	const auto root = pkg->List("");
	ASSERT_EQ(root.size(), 2U);
	const auto runtime_it = std::find_if(root.begin(), root.end(), [](const auto &entry) {
		return entry.name == "Runtime";
	});
	ASSERT_NE(runtime_it, root.end());
	EXPECT_FALSE(runtime_it->is_file);

	const auto runtime = pkg->List("runtime");
	ASSERT_EQ(runtime.size(), 1U);
	EXPECT_EQ(runtime[0].name, "PackageDefinition.txt");
	EXPECT_TRUE(runtime[0].is_file);
}

TEST(PkgArchive, OverlaysCntEntriesUnderSceSys) {
	const std::string param = R"({"titleId":"PKGT00001"})";
	TempFile file(".pkg");
	file.Write(BuildPackage("inner\n", param));

	auto pkg = Common::PkgArchive::Open(file.Path());
	ASSERT_NE(pkg, nullptr);

	const auto entry = pkg->Find("sce_sys/param.json");
	ASSERT_TRUE(entry.has_value());
	EXPECT_TRUE(entry->is_file);
	EXPECT_EQ(entry->size, param.size());

	std::string bytes(param.size(), '\0');
	EXPECT_EQ(pkg->Read(entry->id, 0, static_cast<uint32_t>(bytes.size()), bytes.data()),
	          param.size());
	EXPECT_EQ(bytes, param);

	EXPECT_TRUE(pkg->Find("SCE_SYS/PARAM.JSON").has_value());
	const auto sce_sys = pkg->List("SCE_SYS");
	ASSERT_EQ(sce_sys.size(), 1U);
	EXPECT_EQ(sce_sys[0].name, "param.json");
	EXPECT_TRUE(sce_sys[0].is_file);
}

std::string LargeContent(size_t size) {
	std::string content(size, '\0');
	for (size_t i = 0; i < size; i++) {
		content[i] = static_cast<char>((i * 131u + (i >> 9) * 17u) & 0xffu);
	}
	return content;
}

TEST(PkgArchive, ReadsAcrossContiguousSpans) {
	constexpr uint64_t kImageSize = 0x100000;
	constexpr uint64_t kFileOffset = 0x40000;
	constexpr uint32_t kSpans = 8;
	const std::string content = LargeContent(0x80000);
	TempFile file(".pkg");
	file.Write(BuildPackage(content, R"({"titleId":"PKGT00001"})", kImageSize,
	                        kFileOffset, kSpans));

	auto pkg = Common::PkgArchive::Open(file.Path());
	ASSERT_NE(pkg, nullptr);
	const auto entry = pkg->Find("Runtime/PackageDefinition.txt");
	ASSERT_TRUE(entry.has_value());
	ASSERT_EQ(entry->size, content.size());

	// Whole file, aligned to span boundaries and cut at both ends.
	const std::vector<std::pair<uint64_t, uint32_t>> cases = {
	    {0, static_cast<uint32_t>(content.size())},
	    {0x1000, 0x20000},
	    {0x12345, 0x3abcd},
	    {0x1f000, 0x22000},
	    {content.size() - 0x10000, 0x10000},
	    {0x20000, 0x40000},
	};
	for (const auto &[offset, length] : cases) {
		std::string bytes(length, '\0');
		ASSERT_EQ(pkg->Read(entry->id, offset, length, bytes.data()), length);
		EXPECT_EQ(std::memcmp(bytes.data(), content.data() + offset, length), 0)
		    << "offset=" << offset << " length=" << length;
	}

	// Many threads reading overlapping and aligned requests exercise the cache, inflight
	// reservations and direct span decoding together.
	std::atomic<int> wrong {0};
	std::vector<std::thread> threads;
	for (int t = 0; t < 6; t++) {
		threads.emplace_back([&, t] {
			uint64_t random = static_cast<uint64_t>(t) * 0x9e3779b97f4a7c15ULL + 1;
			for (int i = 0; i < 300; i++) {
				random = random * 6364136223846793005ULL + 1442695040888963407ULL;
				const uint32_t length = 1 + static_cast<uint32_t>((random >> 16) % 0x30000);
				const uint64_t offset =
				    (random >> 32) % (content.size() - length + 1);
				std::string bytes(length, '\0');
				const uint64_t got =
				    pkg->Read(entry->id, offset, length, bytes.data());
				if (got != length ||
				    std::memcmp(bytes.data(), content.data() + offset, length) != 0) {
					wrong.fetch_add(1, std::memory_order_relaxed);
				}
			}
		});
	}
	for (auto &thread : threads) {
		thread.join();
	}
	EXPECT_EQ(wrong.load(), 0);
}

TEST(PkgArchive, ReadsLargeSpansByChunk) {
	constexpr uint64_t kImageSize  = 0x200000;
	constexpr uint64_t kFileOffset = 0x40000;
	constexpr uint32_t kSpans      = 8; // 0x40000-byte spans, two 128 KiB chunks each
	const std::string  content     = LargeContent(0x140000);
	TempFile file(".pkg");
	file.Write(BuildPackage(content, R"({"titleId":"PKGT00001"})", kImageSize,
	                        kFileOffset, kSpans));

	auto pkg = Common::PkgArchive::Open(file.Path());
	ASSERT_NE(pkg, nullptr);
	const auto entry = pkg->Find("Runtime/PackageDefinition.txt");
	ASSERT_TRUE(entry.has_value());

	// First chunk only, then the second chunk (upgrades the cached prefix to the full span),
	// then the first chunk again (hit on the full entry) and a run crossing span/chunk ends.
	const std::vector<std::pair<uint64_t, uint32_t>> cases = {
	    {0x00000, 0x10000},
	    {0x20000, 0x10000},
	    {0x10000, 0x10000},
	    {0x05000, 0x3a000},
	    {0x3f000, 0x22000},
	    {content.size() - 0x18000, 0x18000},
	};
	for (const auto &[offset, length] : cases) {
		std::string bytes(length, '\0');
		ASSERT_EQ(pkg->Read(entry->id, offset, length, bytes.data()), length);
		EXPECT_EQ(std::memcmp(bytes.data(), content.data() + offset, length), 0)
		    << "offset=" << offset << " length=" << length;
	}

	std::atomic<int> wrong {0};
	std::vector<std::thread> threads;
	for (int t = 0; t < 6; t++) {
		threads.emplace_back([&, t] {
			uint64_t random = static_cast<uint64_t>(t) * 0x9e3779b97f4a7c15ULL + 3;
			for (int i = 0; i < 200; i++) {
				random = random * 6364136223846793005ULL + 1442695040888963407ULL;
				const uint32_t length = 1 + static_cast<uint32_t>((random >> 16) % 0x30000);
				const uint64_t offset =
				    (random >> 32) % (content.size() - length + 1);
				std::string bytes(length, '\0');
				const uint64_t got =
				    pkg->Read(entry->id, offset, length, bytes.data());
				if (got != length ||
				    std::memcmp(bytes.data(), content.data() + offset, length) != 0) {
					wrong.fetch_add(1, std::memory_order_relaxed);
				}
			}
		});
	}
	for (auto &thread : threads) {
		thread.join();
	}
	EXPECT_EQ(wrong.load(), 0);
}

#if defined(__linux__)
TEST(PkgArchive, FirstChunkReadSkipsSecondChunk) {
	const auto io_field = [](const char *name) {
		std::ifstream io("/proc/self/io");
		std::string key;
		uint64_t value = 0;
		while (io >> key >> value) {
			if (key == name) {
				return value;
			}
		}
		return uint64_t {0};
	};
	constexpr uint64_t kImageSize  = 0x200000;
	constexpr uint64_t kFileOffset = 0x40000;
	constexpr uint32_t kSpans      = 8;
	const std::string  content     = LargeContent(0x140000);
	TempFile file(".pkg");
	file.Write(BuildPackage(content, R"({"titleId":"PKGT00001"})", kImageSize,
	                        kFileOffset, kSpans));
	auto pkg = Common::PkgArchive::Open(file.Path());
	ASSERT_NE(pkg, nullptr);
	const auto entry = pkg->Find("Runtime/PackageDefinition.txt");
	ASSERT_TRUE(entry.has_value());
	const auto bytes_read = [&](uint64_t offset, uint32_t length) {
		const uint64_t before = io_field("rchar:");
		const uint64_t itself = io_field("rchar:") - before;
		const uint64_t start  = io_field("rchar:");
		std::string    bytes(length, '\0');
		EXPECT_EQ(pkg->Read(entry->id, offset, length, bytes.data()), length);
		const uint64_t took = io_field("rchar:") - start - itself;
		EXPECT_EQ(std::memcmp(bytes.data(), content.data() + offset, length), 0);
		return took;
	};
	// File offset 0 is image offset 0x40000, the start of a 256 KiB span made of two
	// 128 KiB raw chunks. The first half reads one chunk; a later second-half read upgrades
	// the cached prefix by reading and decoding only chunk 1. A cold second-half read of the
	// next span still needs both chunks.
	const uint64_t first_half  = bytes_read(0x10000, 0x10000);
	const uint64_t chunk1_only = bytes_read(0x20000, 0x10000);
	const uint64_t cold_second = bytes_read(0x60000, 0x10000);
	EXPECT_EQ(first_half, 0x20000ULL);
	EXPECT_EQ(chunk1_only, 0x20000ULL);
	EXPECT_EQ(cold_second, 0x40000ULL);
}
#endif

#if defined(__linux__)
TEST(PkgArchive, OneReadCoversCutSpanEnds) {
	const auto reads = [] {
		std::ifstream io("/proc/self/io");
		std::string key;
		uint64_t value = 0;
		while (io >> key >> value) {
			if (key == "syscr:") {
				return value;
			}
		}
		return uint64_t {0};
	};
	constexpr uint64_t kImageSize = 0x100000;
	constexpr uint64_t kFileOffset = 0x40000;
	constexpr uint32_t kSpans = 8;
	const std::string content = LargeContent(0x80000);
	TempFile file(".pkg");
	file.Write(BuildPackage(content, R"({"titleId":"PKGT00001"})", kImageSize,
	                        kFileOffset, kSpans));
	// File offset 0x1000 is inner offset 0x41000: starts in span 2 and ends in span 5.
	const uint64_t offset = 0x1000;
	const uint32_t length = 0x7e000;
	const auto check = [&](bool one_read, bool coalesce) {
		::setenv("KYTY_PKG_ONE_READ", one_read ? "1" : "0", 1);
		::setenv("KYTY_PKG_COALESCE", coalesce ? "1" : "0", 1);
		auto pkg = Common::PkgArchive::Open(file.Path());
		if (pkg == nullptr) {
			return uint64_t {0};
		}
		const auto entry = pkg->Find("Runtime/PackageDefinition.txt");
		if (!entry) {
			return uint64_t {0};
		}
		// The metadata spans are cached during Open; read a range whose spans are cold.
		std::string bytes(length, '\0');
		const uint64_t before = reads();
		const uint64_t itself = reads() - before;
		const uint64_t start = reads();
		const uint64_t got = pkg->Read(entry->id, offset, length, bytes.data());
		const uint64_t took = reads() - start - itself;
		EXPECT_EQ(got, length);
		EXPECT_EQ(std::memcmp(bytes.data(), content.data() + offset, length), 0);
		return took;
	};
	const uint64_t one = check(true, true);
	const uint64_t no_one = check(false, true);
	const uint64_t none = check(false, false);
	EXPECT_EQ(one, 1ULL);
	EXPECT_GT(no_one, one);
	EXPECT_GT(none, one);
	::unsetenv("KYTY_PKG_ONE_READ");
	::unsetenv("KYTY_PKG_COALESCE");
}
#endif

TEST(PkgArchive, RejectsNonPackageFile) {
	TempFile file(".pkg");
	file.Write({'n', 'o', 't', ' ', 'a', ' ', 'p', 'k', 'g'});
	EXPECT_EQ(Common::PkgArchive::Open(file.Path()), nullptr);
}

TEST(PkgArchive, OpensThroughArchiveVirtualPath) {
	const std::string content = "archive virtual path\n";
	TempFile file(".fpkg");
	file.Write(BuildPackage(content, R"({"titleId":"PKGT00001"})"));

	ASSERT_TRUE(Common::IsSupportedArchive(file.Path()));
	const auto archive = Common::MakeArchivePath(file.Path());
	auto       reader  = Common::OpenArchive(archive);
	ASSERT_NE(reader, nullptr);

	auto entry = Common::OpenArchiveFile(
	    Common::MakeArchivePath(file.Path(), "runtime/packagedefinition.txt"));
	ASSERT_NE(entry, nullptr);
	EXPECT_EQ(entry->Size(), content.size());
	std::string bytes(content.size(), '\0');
	uint32_t    read = 0;
	entry->Read(bytes.data(), static_cast<uint32_t>(bytes.size()), &read);
	EXPECT_EQ(read, content.size());
	EXPECT_EQ(bytes, content);
}

} // namespace

int main(int argc, char **argv) {
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
