// Findings kept from one start of a game to the next, in a file beside its profile.
#pragma once
#include <cstdint>
#include <optional>
#include <string>

#include "graphics/picture/adapters/calibration/findings.h"

namespace Picture::Adapters::Calibration {

struct FindingsFile {
	std::string path {}; // empty: nothing is kept
	// Whose findings they are: the executable and its TAA shader. A file of others is not taken.
	std::string sha256 {};
	uint64_t    shader = 0;
};
// The file's text, and back. `by_picture`: a jitter that was not measured in the picture is not taken either.
std::string             TextOf(const Findings&, const FindingsFile& whose);
std::optional<Findings> FindingsOf(const std::string& text, const FindingsFile& whose, bool by_picture);

std::optional<Findings> Load(const FindingsFile&, bool by_picture);
void                    Save(const FindingsFile&, const Findings&); // whole or not at all

const char* Name(Units);
std::string TextOf(const Gpu::Path&); // "[2,656,0]"

} // namespace Picture::Adapters::Calibration
