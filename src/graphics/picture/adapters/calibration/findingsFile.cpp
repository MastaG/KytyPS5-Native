#include "graphics/picture/adapters/calibration/findingsFile.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <unistd.h>

#include "graphics/picture/facts/json.h"

namespace Picture::Adapters::Calibration {
namespace {
using namespace Facts;

bool UnitsFrom(const std::string& name, Units* out) {
	for (const Units u: {Units::Pixels, Units::Uv, Units::Ndc}) {
		if (name != Name(u)) continue;
		*out = u;
		return true;
	}
	return false;
}

Json JsonOf(const Gpu::Path& path) {
	Json out = Json::array({path.ud});
	for (const uint32_t offset: path.offs) out.push_back(offset);
	return out;
}
Json JsonOf(const Block& block, uint32_t dword) {
	return {{"block", block.buffer ? "buffer" : "table"}, {"path", JsonOf(block.path)}, {"dword", dword}};
}
bool Read(const Json* from, Block* block, uint32_t* dword) {
	uint64_t d = 0;
	if (!JPath(JGet(from, "path"), &block->path) || !JU64(JGet(from, "dword"), &d)) return false;
	block->buffer = JStr(JGet(from, "block")) == "buffer";
	*dword        = static_cast<uint32_t>(d);
	return true;
}

bool ReadJitter(const Json* from, Findings* out) {
	if (!Read(from, &out->jitter, &out->jitter_x) || !UnitsFrom(JStr(JGet(from, "units")), &out->jitter_units)) return false;
	uint64_t y    = 0;
	out->jitter_y = JU64(JGet(from, "dword_y"), &y) ? static_cast<uint32_t>(y) : out->jitter_x + 1u;
	const Json* scale = JGet(from, "scale");
	if (JStr(JGet(from, "method")) == "image_shift" && scale != nullptr && scale->is_array() && scale->size() == 2) {
		out->jitter_kx = JFloat(&(*scale)[0], 0.0f);
		out->jitter_ky = JFloat(&(*scale)[1], 0.0f);
	}
	return true;
}
bool ReadExposure(const Json* from, Findings* out) {
	if (from == nullptr || from->is_null()) return true;
	Findings::Exposure e;
	if (!Read(from, &e.block, &e.dword)) return false;
	out->exposure = e;
	return true;
}
bool ReadMotion(const Json* from, Findings* out) {
	if (from == nullptr || !UnitsFrom(JStr(JGet(from, "units")), &out->motion.units)) return false;
	out->motion.sx = JFloat(JGet(from, "sx"), -1.0f) < 0 ? -1 : 1;
	out->motion.sy = JFloat(JGet(from, "sy"), -1.0f) < 0 ? -1 : 1;
	return true;
}
} // namespace

const char* Name(Units u) {
	return u == Units::Uv ? "uv" : u == Units::Ndc ? "ndc" : "pixels";
}
std::string TextOf(const Gpu::Path& path) {
	return JsonOf(path).dump();
}

std::string TextOf(const Findings& f, const FindingsFile& whose) {
	char shader[24];
	std::snprintf(shader, sizeof(shader), "%016llx", static_cast<unsigned long long>(whose.shader));
	Json j;
	j["schema"]            = "kyty-taa-calibration";
	j["sha256"]            = whose.sha256;
	j["shader_hash"]       = shader;
	j["jitter"]            = JsonOf(f.jitter, f.jitter_x);
	j["jitter"]["dword_y"] = f.jitter_y;
	j["jitter"]["units"]   = Name(f.jitter_units);
	if (f.jitter_kx != 0) {
		j["jitter"]["method"] = "image_shift";
		j["jitter"]["scale"]  = {f.jitter_kx, f.jitter_ky};
	}
	j["exposure"]       = f.exposure ? JsonOf(f.exposure->block, f.exposure->dword) : Json(nullptr);
	j["motion_vectors"] = {{"sx", f.motion.sx}, {"sy", f.motion.sy}, {"units", Name(f.motion.units)}};
	j["depth_inverted"] = f.depth_inverted;
	return j.dump(1) + "\n";
}

std::optional<Findings> FindingsOf(const std::string& text, const FindingsFile& whose, bool by_picture) {
	const Json j = Json::parse(text, nullptr, false);
	if (j.is_discarded() || JStr(JGet(&j, "sha256")) != whose.sha256 ||
	    std::strtoull(JStr(JGet(&j, "shader_hash")).c_str(), nullptr, 16) != whose.shader) {
		return std::nullopt;
	}
	Findings out;
	if (!ReadJitter(JGet(&j, "jitter"), &out) || !ReadExposure(JGet(&j, "exposure"), &out) || !ReadMotion(JGet(&j, "motion_vectors"), &out)) {
		return std::nullopt;
	}
	if (by_picture && (out.jitter_kx == 0 || out.jitter_ky == 0)) return std::nullopt;
	const Json* inverted = JGet(&j, "depth_inverted");
	out.depth_inverted   = inverted == nullptr || !inverted->is_boolean() || inverted->get<bool>();
	return out;
}

std::optional<Findings> Load(const FindingsFile& file, bool by_picture) {
	std::ifstream in(file.path);
	if (file.path.empty() || !in) return std::nullopt;
	return FindingsOf(std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()), file, by_picture);
}

void Save(const FindingsFile& file, const Findings& findings) {
	if (file.path.empty()) return;
	const std::string unfinished = file.path + ".tmp" + std::to_string(getpid());
	FILE*             f          = std::fopen(unfinished.c_str(), "w");
	if (f == nullptr) return;
	const std::string text = TextOf(findings, file);
	std::fwrite(text.data(), 1, text.size(), f);
	std::fclose(f);
	std::rename(unfinished.c_str(), file.path.c_str());
}

} // namespace Picture::Adapters::Calibration
