#include "picture/check.h"

#include <chrono>
#include <cstring>

namespace PictureTests {
Entry*& First() {
	static Entry* first = nullptr;
	return first;
}
void Fail(const char* file, int line, const char* what) {
	std::fprintf(stderr, "%s:%d: failed: %s\n", file, line, what);
	std::abort();
}
} // namespace PictureTests

// [name]: only the tests whose name holds it. [k/n]: the k-th of n parts, every n-th test, so that a build host can run the parts
// side by side (nobody's result depends on another part: each is a process of its own).
int main(int argc, char** argv) {
	unsigned   part = 0, parts = 0;
	char       end   = 0;
	const bool split = argc > 1 && std::sscanf(argv[1], "%u/%u%c", &part, &parts, &end) == 2;
	if (split && (part == 0 || part > parts)) {
		std::fprintf(stderr, "no part %s\n", argv[1]);
		return 1;
	}
	int      n  = 0;
	unsigned at = 0;
	for (auto* e = PictureTests::First(); e != nullptr; e = e->next, at++) {
		if (split ? at % parts != part - 1 : argc > 1 && std::strstr(e->name, argv[1]) == nullptr) continue;
		std::printf("%s\n", e->name);
		std::fflush(stdout);
		const auto began = std::chrono::steady_clock::now();
		e->run();
		const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
		if (took >= 1000) std::printf("  %s: %lld ms\n", e->name, static_cast<long long>(took));
		n++;
	}
	std::printf("picture_tests: %d of %u ok\n", n, at);
	return n != 0 ? 0 : 1;
}
