// The messages between Kyty and an upscaler's server (upscale/wire.h). The helper is another build, for Windows, and keeps copies of them by hand
// in two places. Nothing else compares them: a field moved in one is a wrong picture, or none. This reads the copies' source and does.
#include "graphics/picture/upscale/wire.h"
#include "picture/check.h"

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

using namespace Picture::Upscale::Wire;

namespace {

struct Field {
	std::string name;
	size_t      offset = 0, bytes = 0;
	friend bool operator==(const Field&, const Field&) = default;
};
struct Message {
	size_t             bytes = 0;
	std::vector<Field> fields;
};

// A copy's text without its comments, looked for from this file on: <tree>/tests/picture/wireTests.cpp.
std::string Source(const char* name) {
	const auto    path = std::filesystem::path(__FILE__).parent_path() / "../../beta/hlx-helper" / name;
	std::ifstream in(path);
	CHECK(in.good());
	std::string out;
	for (std::string line; std::getline(in, line);) out += line.substr(0, line.find("//")) + "\n";
	return out;
}

// The layout the compiler gives `struct <name>` in `text`: every member at a multiple of its own size, the whole at one of the largest.
Message Struct(const std::string& text, const std::string& name) {
	struct Type {
		size_t bytes, align;
	};
	static const std::map<std::string, Type> kTypes {
	    {"uint64_t", {8, 8}}, {"uint32_t", {4, 4}}, {"int32_t", {4, 4}}, {"float", {4, 4}}, {"char", {1, 1}}, {"WireRegion", {32, 8}}};
	const std::string head = "struct " + name + " {";
	const size_t      from = text.find(head), to = text.find("};", from);
	CHECK(from != std::string::npos && to != std::string::npos);
	Message            m;
	size_t             align = 1;
	std::istringstream body(text.substr(from + head.size(), to - from - head.size()));
	for (std::string member; std::getline(body, member, ';');) {
		std::istringstream in(member);
		std::string        type;
		if (!(in >> type)) continue;
		CHECK(kTypes.count(type) == 1);
		const Type t = kTypes.at(type);
		for (std::string one; std::getline(in, one, ',');) {
			static const std::regex kOne(R"(\s*(\w+)\s*(?:\[(\w+)\])?\s*)");
			std::smatch             s;
			CHECK(std::regex_match(one, s, kOne));
			const size_t count = !s[2].matched ? 1 : s[2] == "kRegions" ? kRegions : std::stoul(s[2]);
			m.bytes            = (m.bytes + t.align - 1) / t.align * t.align;
			m.fields.push_back({s[1], m.bytes, count * t.bytes});
			m.bytes += count * t.bytes;
		}
		align = std::max(align, t.align);
	}
	m.bytes = (m.bytes + align - 1) / align * align;
	return m;
}

// `const NAME = value` in the text, whichever type.
uint64_t Constant(const std::string& text, const std::string& name) {
	std::smatch s;
	CHECK(std::regex_search(text, s, std::regex("\\b" + name + "\\s*=\\s*(0x[0-9a-fA-F]+|[0-9]+)u?\\s*[,;]")));
	return std::stoull(s[1], nullptr, 0);
}

#define FIELD(STRUCT, NAME) {#NAME, offsetof(STRUCT, NAME), sizeof(STRUCT::NAME)}
const Message kRegion {sizeof(WireRegion),
                       {FIELD(WireRegion, offset), FIELD(WireRegion, w), FIELD(WireRegion, h), FIELD(WireRegion, pitch), FIELD(WireRegion, format),
                        FIELD(WireRegion, bpp), FIELD(WireRegion, pad)}};
const Message kLayout {sizeof(WireLayout),
                       {FIELD(WireLayout, magic), FIELD(WireLayout, count), FIELD(WireLayout, total), FIELD(WireLayout, r), FIELD(WireLayout, flags),
                        FIELD(WireLayout, pad)}};
const Message kLayoutReply {sizeof(WireLayoutReply),
                            {FIELD(WireLayoutReply, magic), FIELD(WireLayoutReply, status), FIELD(WireLayoutReply, size), FIELD(WireLayoutReply, runs_magic),
                             FIELD(WireLayoutReply, runs), FIELD(WireLayoutReply, why)}};
const Message kFrame {sizeof(WireFrame),
                      {FIELD(WireFrame, magic), FIELD(WireFrame, reset), FIELD(WireFrame, id), FIELD(WireFrame, rw), FIELD(WireFrame, rh), FIELD(WireFrame, ow),
                       FIELD(WireFrame, oh), FIELD(WireFrame, jitter), FIELD(WireFrame, mv_scale), FIELD(WireFrame, pre_exposure), FIELD(WireFrame, frame_ms),
                       FIELD(WireFrame, backend), FIELD(WireFrame, pad), FIELD(WireFrame, camera_near), FIELD(WireFrame, camera_far), FIELD(WireFrame, fov_y),
                       FIELD(WireFrame, meters_per_unit), FIELD(WireFrame, sharpen), FIELD(WireFrame, sharpness)}};
const Message kDone {sizeof(WireDone),
                     {FIELD(WireDone, magic), FIELD(WireDone, status), FIELD(WireDone, id), FIELD(WireDone, gpu_ms_total), FIELD(WireDone, gpu_ms_hlx),
                      FIELD(WireDone, cpu_ms), FIELD(WireDone, pad)}};
const Message kSubmitted {sizeof(WireSubmitted), {FIELD(WireSubmitted, magic), FIELD(WireSubmitted, status), FIELD(WireSubmitted, id)}};
const Message kGo {sizeof(WireGo), {FIELD(WireGo, magic), FIELD(WireGo, cancel), FIELD(WireGo, id)}};
#undef FIELD

void Same(const Message& ours, const Message& theirs) {
	CHECK(ours.fields == theirs.fields);
	CHECK(ours.bytes == theirs.bytes);
}
void SameInBoth(const std::string& copy) {
	Same(kRegion, Struct(copy, "WireRegion"));
	Same(kLayout, Struct(copy, "Layout"));
	Same(kLayoutReply, Struct(copy, "LayoutReply"));
	Same(kFrame, Struct(copy, "Frame"));
	CHECK(Constant(copy, "kLayoutMagic") == kLayoutMagic && Constant(copy, "kFrameMagic") == kFrameMagic && Constant(copy, "kDoneMagic") == kDoneMagic);
	CHECK(Constant(copy, "kRunsMagic") == kRunsMagic && Constant(copy, "kRunsVulkan") == kRunsVulkan);
	CHECK(copy.find("{ kColor, kDepth, kMotion, kReactive, kComposition, kOutput, kRegions }") != std::string::npos); // the images' order
}

} // namespace

PICTURE_TEST(WireNumbers) {
	const auto at = [](const Message& m) {
		std::vector<size_t> out;
		for (const Field& f: m.fields) out.push_back(f.offset);
		return out;
	};
	CHECK(kRegion.bytes == 32 && at(kRegion) == (std::vector<size_t> {0, 8, 12, 16, 20, 24, 28}));
	CHECK(kLayout.bytes == 216 && at(kLayout) == (std::vector<size_t> {0, 4, 8, 16, 208, 212}));
	CHECK(kLayoutReply.bytes == 160 && at(kLayoutReply) == (std::vector<size_t> {0, 4, 8, 56, 60, 64}) && kLayoutReplyV1 == 56);
	CHECK(kFrame.bytes == 88 && at(kFrame) == (std::vector<size_t> {0, 4, 8, 16, 20, 24, 28, 32, 40, 48, 52, 56, 60, 64, 68, 72, 76, 80, 84}));
	CHECK(kDone.bytes == 32 && at(kDone) == (std::vector<size_t> {0, 4, 8, 16, 20, 24, 28}));
	CHECK(kSubmitted.bytes == 16 && at(kSubmitted) == (std::vector<size_t> {0, 4, 8}));
	CHECK(kGo.bytes == 16 && at(kGo) == (std::vector<size_t> {0, 4, 8}));
}

// The word for too little memory is the server's in this process. The helper says 0 and -1 only: nothing of its is taken for that word.
PICTURE_TEST(WireHelperStatus) {
	int answers = 0;
	for (const char* name: {"hlx_server.cpp", "vk/hlx_run_vulkan.inc", "vk/hlx_wire.h"}) {
		const std::string       text = Source(name);
		static const std::regex kSets(R"(\.status\s*=([^=;]*);)"), kDone(R"(Done done \{kDoneMagic,([^;]*), f\.id,)"), kReply(R"(LayoutReply\s+rep \{kLayoutMagic,([^,]*),)");
		for (const auto& [what, value]: {std::pair {&kSets, R"(\s*-1)"}, std::pair {&kDone, R"([^?]*\? 0 : -1)"}, std::pair {&kReply, R"(\s*0)"}}) {
			for (std::sregex_iterator i(text.begin(), text.end(), *what), end; i != end; ++i, answers++) CHECK(std::regex_match((*i)[1].str(), std::regex(value)));
		}
	}
	CHECK(answers == 6); // of each route: the layout's, one it refuses, and a frame's
	CHECK(kStatusOk == 0 && kStatusFailed == -1 && kStatusNoRoom != kStatusOk && kStatusNoRoom != kStatusFailed);
}

PICTURE_TEST(WireHelperD3d12Copy) {
	const std::string copy = Source("hlx_server.cpp");
	SameInBoth(copy);
	Same(kDone, Struct(copy, "Done"));
	CHECK(Constant(copy, "kRunsD3d12") == kRunsD3d12);
}

PICTURE_TEST(WireHelperVulkanCopy) {
	const std::string copy = Source("vk/hlx_wire.h");
	SameInBoth(copy);
	Same(kSubmitted, Struct(copy, "Submitted"));
	Same(kGo, Struct(copy, "GoMsg"));
	CHECK(Constant(copy, "kPrepMagic") == kPrepMagic && Constant(copy, "kGoMagic") == kGoMagic && Constant(copy, "kGoFenceMagic") == kGoFenceMagic);
	CHECK(Constant(copy, "kSubmittedMagic") == kSubmittedMagic);
	CHECK(Constant(copy, "kLayoutWantSubmitted") == kLayoutWantSubmitted && Constant(copy, "kLayoutEarlyStart") == kLayoutEarlyStart);
	// Its answer has two more fields, which it does not send: what it sends ends where they begin.
	Message done = Struct(copy, "Done");
	CHECK(done.fields.size() == kDone.fields.size() + 2 && done.fields[kDone.fields.size()].name == "gpu_ts_begin");
	CHECK(done.fields[kDone.fields.size()].offset == kDone.bytes);
	done.fields.resize(kDone.fields.size());
	CHECK(done.fields == kDone.fields);
	const std::string use = Source("vk/hlx_run_vulkan.inc");
	CHECK(use.find("kDoneSent = offsetof(Done, gpu_ts_begin);") != std::string::npos);
}
