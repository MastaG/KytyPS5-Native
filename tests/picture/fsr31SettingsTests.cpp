#include "graphics/picture/control/fsr31Settings.h"
#include "picture/check.h"

#include <map>
#include <string>

namespace {
std::map<std::string, std::string> g_variables; // a function pointer has no state of its own

Picture::Upscale::Fsr31::Settings With(std::map<std::string, std::string> variables) {
	g_variables = std::move(variables);
	return Picture::Control::ParseFsr31Settings([](const char* name) -> const char* {
		const auto it = g_variables.find(name);
		return it == g_variables.end() ? nullptr : it->second.c_str();
	});
}
} // namespace

PICTURE_TEST(Fsr31Settings) {
	CHECK(!With({}).graphics_queue && With({}).timing_csv.empty());
	CHECK(With({{"KYTY_FSR3_QUEUE", "graphics"}}).graphics_queue);
	CHECK(With({{"KYTY_FSR3_FP16", "1"}}).half_precision && With({}).half_precision && With({{"KYTY_FSR3_FP16", ""}}).half_precision && !With({{"KYTY_FSR3_FP16", "0"}}).half_precision);
	for (const char* other: {"", "compute", "graphic", "graphics1", "Graphics", "1"}) CHECK(!With({{"KYTY_FSR3_QUEUE", other}}).graphics_queue);
	const auto csv = With({{"KYTY_FSR3_TIMING_CSV", "/tmp/a.csv"}});
	CHECK(csv.timing_csv == "/tmp/a.csv" && !csv.graphics_queue && With({{"KYTY_FSR3_TIMING_CSV", ""}}).timing_csv.empty());
}
