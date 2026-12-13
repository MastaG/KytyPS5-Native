#include "kernel/memoryBudget.h"

#include <gtest/gtest.h>

#include <cstdint>

// The physical-memory plan a title sees. The base numbers are the ones run 20261126-234819 logged
// (`flexible memory size = 448 MiB, direct memory size = 12288 MiB`) and the reason a title can need
// more: the open-world title asks for 6,181 MiB of live direct memory plus one 6,228 MiB allocation,
// all sizes hardcoded in its eboot, which is 12,409 MiB in a 12,288 MiB arena.

namespace {

namespace Memory = Libs::LibKernel::Memory;

constexpr uint64_t MiB = 1024ull * 1024ull;

} // namespace

TEST(PlanGuestMemory, MatchesTheLoggedConsoleSplit) {
	const auto plan = Memory::PlanGuestMemory(12800 * MiB, 64 * MiB, 0, 448 * MiB, 0);
	ASSERT_TRUE(plan.valid);
	EXPECT_EQ(plan.guest_memory, 12736ull * MiB);
	EXPECT_EQ(plan.direct, 12288ull * MiB);
}

TEST(PlanGuestMemory, TrinityAddsTheProMemory) {
	const auto base    = Memory::PlanGuestMemory(12800 * MiB, 64 * MiB, 0, 448 * MiB, 0);
	const auto trinity = Memory::PlanGuestMemory((12800ull + 1216ull) * MiB, 64 * MiB, 0, 448 * MiB, 0);
	ASSERT_TRUE(trinity.valid);
	EXPECT_EQ(trinity.direct, base.direct + 1216ull * MiB);
}

TEST(PlanGuestMemory, TableOverheadAndFlexibleAreCarvedOut) {
	// 128 MiB of extra tables: the arena shrinks, direct memory shrinks with it.
	const auto plan = Memory::PlanGuestMemory(12800 * MiB, 64 * MiB, 128 * MiB, 448 * MiB, 0);
	ASSERT_TRUE(plan.valid);
	EXPECT_EQ(plan.guest_memory, 12608ull * MiB);
	EXPECT_EQ(plan.direct, 12160ull * MiB);
}

TEST(PlanGuestMemory, OverrideGrowsTheArenaToAnAbsoluteDirectSize) {
	const auto plan = Memory::PlanGuestMemory(12800 * MiB, 64 * MiB, 0, 448 * MiB, 12480);
	ASSERT_TRUE(plan.valid);
	EXPECT_EQ(plan.direct, 12480ull * MiB);
	EXPECT_EQ(plan.guest_memory, 12928ull * MiB); // direct + flexible
	// The title's plan for the open-world title fits with room to spare.
	EXPECT_GE(plan.direct, (6181ull + 6228ull) * MiB);
}

TEST(PlanGuestMemory, OverrideNeverShrinksTheConsoleArena) {
	const auto plan = Memory::PlanGuestMemory(12800 * MiB, 64 * MiB, 0, 448 * MiB, 12000);
	ASSERT_TRUE(plan.valid);
	EXPECT_EQ(plan.direct, 12288ull * MiB);
	EXPECT_EQ(plan.guest_memory, 12736ull * MiB);
}

TEST(PlanGuestMemory, RejectsABudgetThatCannotHoldItsReservations) {
	EXPECT_FALSE(Memory::PlanGuestMemory(512 * MiB, 64 * MiB, 0, 448 * MiB, 0).valid);
}

TEST(ParseDirectMemoryMiB, ReadsDecimalMiBAndIgnoresJunk) {
	EXPECT_EQ(Memory::ParseDirectMemoryMiB(nullptr), 0ull);
	EXPECT_EQ(Memory::ParseDirectMemoryMiB(""), 0ull);
	EXPECT_EQ(Memory::ParseDirectMemoryMiB("12480"), 12480ull);
	EXPECT_EQ(Memory::ParseDirectMemoryMiB("0"), 0ull);
	EXPECT_EQ(Memory::ParseDirectMemoryMiB("12x"), 0ull);
	EXPECT_EQ(Memory::ParseDirectMemoryMiB("-5"), 0ull);
	EXPECT_EQ(Memory::ParseDirectMemoryMiB("9999999999999"), 0ull); // above 1 TiB
}

int main(int argc, char** argv) {
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
