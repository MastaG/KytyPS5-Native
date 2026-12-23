// The emulator's profile parser against the scanner's real output, and that output against the file Kyty ships. Built with -fno-exceptions like Kyty, so a
// malformed profile must be rejected without aborting.
//   profile_test <PPSA26344, scanned> <shipped: beta/title-profiles/PPSA26344-*.json> <PPSA01341, scanned> <PPSA21567, scanned> <scratch dir>
#include "graphics/picture/titles/profileReader.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>

using Json = nlohmann::json;
using Picture::Facts::TitleProfile;
using Picture::Titles::LoadProfile;

static int g_fail = 0;
#define CHECK(c)                                                              \
	do {                                                                      \
		if (!(c)) {                                                           \
			std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
			g_fail++;                                                         \
		}                                                                     \
	} while (0)

static TitleProfile FromText(const std::string& dir, const char* name, const std::string& text) {
	const std::string path = dir + "/" + name;
	std::ofstream(path) << text;
	return LoadProfile(path);
}

int main(int argc, char** argv) {
	if (argc != 6) return 2;
	const TitleProfile b = LoadProfile(argv[2]);
	CHECK(b.usable && b.fsr3 && b.render_sizes && b.fsr3->executor_returns.size() == 2);
	if (g_fail != 0) return 1;
	const TitleProfile y = LoadProfile(argv[1]);
	CHECK(y.usable && y.fsr3 && y.render_sizes);
	if (g_fail != 0) return 1;
	const auto &calls = *y.fsr3, &shipped = *b.fsr3;
	const auto &sizes = *y.render_sizes, &shipped_sizes = *b.render_sizes;
	CHECK(y.base == b.base);
	for (const uint64_t at: shipped.executor_returns) CHECK(calls.IsExecutorReturn(at)); // derived set covers the verified PCs
	CHECK(calls.job_slot == shipped.job_slot && calls.backend_slot == shipped.backend_slot && calls.description_slot == shipped.description_slot);
	CHECK(calls.dispatcher_return == shipped.dispatcher_return);
	CHECK(calls.dispatcher_first == shipped.dispatcher_first && calls.dispatcher_end == shipped.dispatcher_end);
	CHECK(calls.header_first == shipped.header_first && calls.header_last == shipped.header_last && calls.header_magic == shipped.header_magic);
	CHECK(y.fingerprint.size() == b.fingerprint.size());
	for (size_t i = 0; i < y.fingerprint.size() && i < b.fingerprint.size(); i++) {
		CHECK(y.fingerprint[i].va == b.fingerprint[i].va && y.fingerprint[i].value == b.fingerprint[i].value &&
		      y.fingerprint[i].bytes == b.fingerprint[i].bytes);
	}
	CHECK(sizes.sizes == shipped_sizes.sizes && sizes.held == shipped_sizes.held && sizes.entry == shipped_sizes.entry &&
	      sizes.sizes_at == shipped_sizes.sizes_at && sizes.now == shipped_sizes.now && sizes.scale == shipped_sizes.scale);
	CHECK(y.sha256 == b.sha256);
	CHECK(calls.IsDispatcherReturn(shipped.dispatcher_return) && !calls.IsDispatcherReturn(shipped.dispatcher_return + 1));
	for (int k: {3, 4}) { // PSSR titles: identified, not usable by this build, with the scanner's reason
		const TitleProfile p = LoadProfile(argv[k]);
		CHECK(!p.usable && !p.why.empty() && !p.fsr3);
	}
	const std::string dir = argv[5];
	CHECK(!LoadProfile(dir + "/missing.json").usable);
	CHECK(!FromText(dir, "bad.json", "{\"runtime\": [1, 2").usable);
	CHECK(!FromText(dir, "array.json", "[]").usable);
	CHECK(!FromText(dir, "adapter.json", "{\"runtime\": {\"adapter\": \"psml_legacy_r2\"}}").usable);
	CHECK(!FromText(dir, "types.json", "{\"runtime\": {\"adapter\": \"ffx_agc_fsr3upscaler_v1\", \"executor_return_rvas\": \"x\","
	                                   " \"executor_job_slot\": \"-176\"}}").usable);
	// A negative value where an address belongs is rejected, not wrapped.
	std::ifstream     in(argv[1]);
	std::string       text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	Json              j = Json::parse(text, nullptr, false);
	j["runtime"]["shader_header_range"] = {-1, 5};
	CHECK(!FromText(dir, "negative.json", j.dump()).usable);
	j = Json::parse(text, nullptr, false);
	j["runtime"]["executor_job_slot"] = 176; // a slot above the frame pointer is not a local
	CHECK(!FromText(dir, "slot.json", j.dump()).usable);
	j = Json::parse(text, nullptr, false);
	j["runtime"]["resolution_controller"] = nullptr; // no controller: usable, presets unavailable
	const TitleProfile nd = FromText(dir, "nodrs.json", j.dump());
	CHECK(nd.usable && !nd.render_sizes);
	std::printf("%s (%d failures)\n", g_fail ? "FAILED" : "OK", g_fail);
	return g_fail ? 1 : 0;
}
