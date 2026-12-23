// The tests of graphics/picture: one program (picture_tests), a file per module, no game, no GPU, no settings.
#pragma once
#include <cstdio>
#include <cstdlib>

namespace PictureTests {
using Test = void (*)();
struct Entry {
	const char* name;
	Test        run;
	Entry*      next;
};
Entry*& First();
struct Add {
	Add(const char* name, Test run): entry {name, run, First()} { First() = &entry; }
	Entry entry;
};
[[noreturn]] void Fail(const char* file, int line, const char* what);
} // namespace PictureTests

#define PICTURE_TEST(NAME)                                                                                                             \
	static void                 NAME();                                                                                                \
	static PictureTests::Add    add_##NAME {#NAME, NAME};                                                                              \
	static void                 NAME()
#define CHECK(CONDITION) ((CONDITION) ? void() : PictureTests::Fail(__FILE__, __LINE__, #CONDITION))
