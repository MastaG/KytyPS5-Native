#include "common/mallocTuning.h"

#include <gtest/gtest.h>

#include <cstddef>

// KYTY_MALLOC_MMAP_THRESHOLD parsing: what fixes the threshold and what leaves glibc's own.

namespace {

namespace Process = Common::Process;

constexpr size_t KiB = 1024;
constexpr size_t MiB = 1024 * 1024;

} // namespace

TEST(MallocMmapThreshold, OffValuesLeaveGlibcAlone) {
	EXPECT_FALSE(Process::ParseMallocMmapThreshold(nullptr));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold(""));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("0"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("off"));
}

TEST(MallocMmapThreshold, BytesAndSuffixes) {
	EXPECT_EQ(Process::ParseMallocMmapThreshold("262144"), 256 * KiB);
	EXPECT_EQ(Process::ParseMallocMmapThreshold("256K"), 256 * KiB);
	EXPECT_EQ(Process::ParseMallocMmapThreshold("256k"), 256 * KiB);
	EXPECT_EQ(Process::ParseMallocMmapThreshold("1M"), 1 * MiB);
	EXPECT_EQ(Process::ParseMallocMmapThreshold("4096"), 4 * KiB);
	EXPECT_EQ(Process::ParseMallocMmapThreshold("32M"), 32 * MiB);
}

TEST(MallocMmapThreshold, OutOfRangeIsRefused) {
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("4095"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("1K"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("3K"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("33M"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("33554433"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("99999999999999999999999"));
}

TEST(MallocMmapThreshold, GarbageIsRefused) {
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("K"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("256KB"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("256 K"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("-1"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("on"));
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("0x40000"));
}

TEST(MallocMmapThreshold, SuffixEdges) {
	EXPECT_EQ(Process::ParseMallocMmapThreshold("4K"), 4 * KiB);
	EXPECT_EQ(Process::ParseMallocMmapThreshold("32768K"), 32 * MiB);
	EXPECT_EQ(Process::ParseMallocMmapThreshold("33554432"), 32 * MiB);
	EXPECT_FALSE(Process::ParseMallocMmapThreshold("32769K"));
}

// The switch itself: unset and empty never reach mallopt; a bad value is reported and not used; a good one is applied
// (in this test process, where it is harmless).
TEST(MallocMmapThreshold, ApplyIsOptIn) {
	EXPECT_EQ(Process::ApplyMallocTuning(nullptr), Process::MallocTuning::Unset);
	EXPECT_EQ(Process::ApplyMallocTuning(""), Process::MallocTuning::Unset);
	EXPECT_EQ(Process::ApplyMallocTuning("off"), Process::MallocTuning::NotUsed);
	EXPECT_EQ(Process::ApplyMallocTuning("256KB"), Process::MallocTuning::NotUsed);
#if defined(__GLIBC__)
	EXPECT_EQ(Process::ApplyMallocTuning("256K"), Process::MallocTuning::Fixed);
#endif
}

int main(int argc, char** argv) {
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
