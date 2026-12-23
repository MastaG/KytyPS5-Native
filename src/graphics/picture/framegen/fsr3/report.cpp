#include "graphics/picture/framegen/fsr3/report.h"

#include <cstdarg>
#include <cstdio>

namespace Picture::FrameGen::Fsr3 {

void Report(const char* format, ...) {
	char         line[512];
	std::va_list args;
	va_start(args, format);
	std::vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	std::fprintf(stderr, "[frame generation] %s", line);
}

void Health::Fail(const char* format, ...) {
	char         cause[500];
	std::va_list args;
	va_start(args, format);
	std::vsnprintf(cause, sizeof(cause), format, args);
	va_end(args);
	Report("%s; off\n", cause);
	off(made_frame ? "it stopped by itself" : "it could not start");
	failed = true;
}

} // namespace Picture::FrameGen::Fsr3
