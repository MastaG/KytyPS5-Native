#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_CLOCKTEXT_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_CLOCKTEXT_H_

#include <cstdint>
#include <ctime>
#include <string>

namespace Libs {

// HH:MM here where this machine is, of a time since 1970.
[[nodiscard]] inline std::string ClockText(int64_t seconds) {
	const std::time_t t = seconds;
	std::tm           tm {};
#if defined(_WIN32)
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	char buffer[8];
	std::strftime(buffer, sizeof(buffer), "%H:%M", &tm);
	return buffer;
}

} // namespace Libs

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_CLOCKTEXT_H_
