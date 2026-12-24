// A profile that tools/upscaler-scan has made of a game's executable against the shipped one for the same executable: every fact of the game's FSR 3
// has to be the same. For a change of the scanner; it needs a copy of the game, so it is not among the tests that a build runs.
//   scanned_profile_test <scanned> <shipped: beta/title-profiles/...>
#include "graphics/picture/titles/profileReader.h"

#include <cstdio>

namespace {
int g_failed = 0;
void Same(const char* what, bool same) {
	if (same) return;
	std::fprintf(stderr, "another %s\n", what);
	g_failed++;
}
} // namespace

int main(int argc, char** argv) {
	if (argc != 3) {
		std::fprintf(stderr, "scanned_profile_test <scanned> <shipped>\n");
		return 2;
	}
	const auto a = Picture::Titles::LoadProfile(argv[1]), b = Picture::Titles::LoadProfile(argv[2]);
	if (!a.fsr3 || !b.fsr3) {
		std::fprintf(stderr, "no facts of an FSR 3: \"%s\", \"%s\"\n", a.why.c_str(), b.why.c_str());
		return 1;
	}
	Same("executable", a.sha256 == b.sha256 && a.base == b.base);
	const auto &x = *a.fsr3, &y = *b.fsr3;
	for (const uint64_t at: y.executor_returns) Same("return address (one is missing)", x.IsExecutorReturn(at));
	Same("place on the stack", x.job_slot == y.job_slot && x.backend_slot == y.backend_slot && x.description_slot == y.description_slot);
	Same("dispatcher", x.dispatcher_return == y.dispatcher_return && x.dispatcher_first == y.dispatcher_first && x.dispatcher_end == y.dispatcher_end);
	Same("range of shader headers", x.header_first == y.header_first && x.header_last == y.header_last && x.header_magic == y.header_magic);
	Same("fingerprint", a.fingerprint.size() == b.fingerprint.size());
	for (size_t i = 0; i < a.fingerprint.size() && i < b.fingerprint.size(); i++) {
		Same("fingerprint", a.fingerprint[i].va == b.fingerprint[i].va && a.fingerprint[i].value == b.fingerprint[i].value && a.fingerprint[i].bytes == b.fingerprint[i].bytes);
	}
	Same("table of render sizes", a.render_sizes.has_value() == b.render_sizes.has_value());
	if (a.render_sizes && b.render_sizes) {
		const auto &s = *a.render_sizes, &t = *b.render_sizes;
		Same("table of render sizes", s.sizes == t.sizes && s.held == t.held && s.entry == t.entry && s.sizes_at == t.sizes_at && s.now == t.now && s.scale == t.scale);
	}
	std::printf("%s\n", g_failed == 0 ? "the same facts" : "FAILED");
	return g_failed == 0 ? 0 : 1;
}
