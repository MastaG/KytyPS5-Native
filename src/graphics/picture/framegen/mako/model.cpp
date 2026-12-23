#include "graphics/picture/framegen/mako/model.h"

#include <array>
#include <cstdio>
#include <cstring>

namespace Picture::FrameGen::Mako {
namespace {

bool ReadFile(const std::string& path, std::vector<uint8_t>* out) {
	FILE* f = std::fopen(path.c_str(), "rb");
	if (f == nullptr) return false;
	std::fseek(f, 0, SEEK_END);
	const long n = std::ftell(f);
	std::fseek(f, 0, SEEK_SET);
	if (n <= 0 || n > (16L << 20)) {
		std::fclose(f);
		return false;
	}
	out->resize(static_cast<size_t>(n));
	const bool ok = std::fread(out->data(), 1, out->size(), f) == out->size();
	std::fclose(f);
	return ok;
}

uint32_t Fnv(const std::vector<uint8_t>& bytes) {
	uint32_t h = 2166136261u;
	for (uint8_t c: bytes) h = (h ^ c) * 16777619u;
	return h;
}

struct Tensor {
	const char* name;
	uint32_t    inputs, outputs;
	size_t      Floats() const { return static_cast<size_t>(inputs) * outputs + outputs; }
};
constexpr std::array<Tensor, 2> kTensors {{{"mixture.0", 22, 8}, {"mixture.2", 8, 3}}};

} // namespace

std::optional<std::vector<float>> ParseWeights(std::span<const uint8_t> file, std::string* why) {
	const auto fail = [&](std::string text) {
		*why = std::move(text);
		return std::nullopt;
	};
	const auto u32 = [&](size_t at) {
		uint32_t v = 0;
		std::memcpy(&v, file.data() + at, 4);
		return v;
	};
	if (file.size() < 12 || std::memcmp(file.data(), "MFGTVQ", 6) != 0) return fail("not a MAKO FG weights file");
	if (const uint32_t count = u32(8); count != kTensors.size()) return fail("unexpected tensor count " + std::to_string(count));
	size_t             at = 12;
	std::vector<float> out;
	for (const auto& t: kTensors) {
		if (at + 4 > file.size()) break;
		const uint32_t length = u32(at);
		at += 4;
		if (at + length + 16 > file.size() || std::string(reinterpret_cast<const char*>(file.data() + at), length) != t.name) {
			return fail(std::string("expected tensor ") + t.name);
		}
		at += length;
		if (u32(at) != t.inputs || u32(at + 4) != t.outputs) return fail(std::string("unexpected shape of ") + t.name);
		at += 16;
		if (at + t.Floats() * 4 > file.size()) return fail("file too short");
		const size_t have = out.size();
		out.resize(have + t.Floats());
		std::memcpy(out.data() + have, file.data() + at, t.Floats() * 4);
		at += t.Floats() * 4;
	}
	if (out.size() != kWeights || at != file.size()) return fail("unexpected size");
	return out;
}

int PatchStorageFormat(std::vector<uint32_t>* words, uint32_t format) {
	constexpr uint32_t kOpTypeImage = 25, kStorage = 2, kRgba8 = 4;
	int                n = 0;
	for (size_t i = 5; i < words->size();) { // (5: the header)
		uint32_t* op     = words->data() + i;
		const auto length = op[0] >> 16u;
		if (length == 0 || i + length > words->size()) break;
		if ((op[0] & 0xffffu) == kOpTypeImage && length >= 9 && op[7] == kStorage && op[8] == kRgba8) {
			op[8] = format;
			n++;
		}
		i += length;
	}
	return n;
}

std::optional<Model> LoadModel(const std::string& dir, std::string* why) {
	const auto fail = [&](std::string text) {
		*why = std::move(text);
		return std::nullopt;
	};
	if (dir.empty()) return fail("KYTY_MAKO_FG_PACKAGE is not set (the directory with MAKO FG's transport.spv and weights.bin)");
	std::vector<uint8_t> transport, weights;
	if (!ReadFile(dir + "/transport.spv", &transport) || transport.size() % 4 != 0 || !ReadFile(dir + "/weights.bin", &weights)) {
		return fail("cannot read transport.spv and weights.bin in " + dir +
		            " (set KYTY_MAKO_FG_PACKAGE, or download MAKO FG's model on the Decky plugin's Setup tab)");
	}
	auto parsed = ParseWeights(weights, why);
	if (!parsed) return fail("weights.bin: " + *why);
	Model m;
	m.weights = std::move(*parsed);
	m.transport_sdr.resize(transport.size() / 4);
	std::memcpy(m.transport_sdr.data(), transport.data(), transport.size());
	if (m.transport_sdr[0] != 0x07230203u) return fail("transport.spv is not SPIR-V");
	m.transport_hdr = m.transport_sdr;
	if (PatchStorageFormat(&m.transport_hdr, kSpirvRgb10A2) != 1) {
		return fail("transport.spv: not the storage image this runtime knows (MAKO FG V1.33)");
	}
	char files[128];
	std::snprintf(files, sizeof(files), "transport.spv (%zu bytes, fnv %08x) and weights.bin (211 weights, fnv %08x) from ", transport.size(),
	              Fnv(transport), Fnv(weights));
	m.origin = files + dir;
	return m;
}

} // namespace Picture::FrameGen::Mako
