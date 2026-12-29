#include "graphics/picture/framegen/paceLog.h"

#include "graphics/picture/base/base.h"

#include <cstdarg>

namespace Picture::FrameGen {

PaceLog::~PaceLog() {
	if (file_ != nullptr) std::fclose(file_);
}

bool PaceLog::Open() {
	if (file_ == nullptr && !path_.empty()) {
		file_ = std::fopen(path_.c_str(), "w");
		path_.clear(); // one try
	}
	return file_ != nullptr && lines_ < most_;
}

void PaceLog::Written() {
	lines_++;
	if (lines_ % 256 == 0 || lines_ == most_) std::fflush(file_); // (a run that ends badly keeps most of it)
}

void PaceLog::Line(char kind, double value) {
	std::lock_guard lock(mutex_);
	if (!Open()) return;
	std::fprintf(file_, "%c %.6f\n", kind, value);
	Written();
}

void PaceLog::Line(char kind, double value, int extra) {
	std::lock_guard lock(mutex_);
	if (!Open()) return;
	std::fprintf(file_, "%c %.6f %d\n", kind, value, extra);
	Written();
}

void PaceLog::Words(char kind, const char* format, ...) {
	const double    now = MonoSec();
	std::lock_guard lock(mutex_);
	if (!Open()) return;
	std::fprintf(file_, "%c %.6f ", kind, now);
	std::va_list rest;
	va_start(rest, format);
	std::vfprintf(file_, format, rest);
	va_end(rest);
	std::fputc('\n', file_);
	Written();
}

} // namespace Picture::FrameGen
