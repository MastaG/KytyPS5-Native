#include "graphics/picture/base/base.h"
#include "picture/check.h"

#include <cmath>
#include <string>

using namespace Picture;

namespace {
std::string g_line;
}

PICTURE_TEST(BaseLogLine) {
	LogSetSink([](const char* line) { g_line = line; });
	LogJson("{\"event\":\"%s\",\"n\":%d}", "x", 7);
	CHECK(g_line == "{\"event\":\"x\",\"n\":7}");
	LogJson("%s", std::string(9000, 'a').c_str());
	CHECK(g_line.size() == 8191);
	LogSetSink(nullptr);
}

PICTURE_TEST(BaseHalf) {
	CHECK(HalfToFloat(0x0000) == 0.0f && HalfToFloat(0x3c00) == 1.0f && HalfToFloat(0xc000) == -2.0f);
	CHECK(HalfToFloat(0x7bff) == 65504.0f && HalfToFloat(0x0400) == std::ldexp(1.0f, -14));
	CHECK(HalfToFloat(0x0001) == std::ldexp(1.0f, -24) && HalfToFloat(0x83ff) == -std::ldexp(1023.0f, -24));
	CHECK(std::isinf(HalfToFloat(0x7c00)) && HalfToFloat(0xfc00) < 0 && std::isnan(HalfToFloat(0x7e01)));
}

PICTURE_TEST(BaseClockRises) {
	const double a = MonoSec(), b = MonoSec();
	CHECK(a > 0 && b >= a);
}

PICTURE_TEST(BaseFirstFew) {
	FirstFew few {2};
	CHECK(few() && few() && !few() && !few());
	FirstFew none {0};
	CHECK(!none());
}
