#include "graphics/picture/framegen/paceLog.h"

namespace Picture::FrameGen {

PaceLog::~PaceLog() {
	if (file_ != nullptr) std::fclose(file_);
}

bool PaceLog::Open() {
	if (file_ == nullptr && !path_.empty()) {
		file_ = std::fopen(path_.c_str(), "w");
		path_.clear(); // one try
	}
	return file_ != nullptr && lines_ < kLines;
}

void PaceLog::Written() {
	lines_++;
	if (lines_ % 256 == 0 || lines_ == kLines) std::fflush(file_); // (a run that ends badly keeps most of it)
}

void PaceLog::Line(char kind, double value) {
	if (!Open()) return;
	std::fprintf(file_, "%c %.6f\n", kind, value);
	Written();
}

void PaceLog::Line(char kind, double value, int extra) {
	if (!Open()) return;
	std::fprintf(file_, "%c %.6f %d\n", kind, value, extra);
	Written();
}

} // namespace Picture::FrameGen
