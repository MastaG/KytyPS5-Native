#include "picture/check.h"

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

int main(int argc, char** argv) { // [name]: only the tests whose name holds it
	int n = 0;
	for (auto* e = PictureTests::First(); e != nullptr; e = e->next) {
		if (argc > 1 && std::strstr(e->name, argv[1]) == nullptr) continue;
		std::printf("%s\n", e->name);
		std::fflush(stdout);
		e->run();
		n++;
	}
	std::printf("picture_tests: %d ok\n", n);
	return n != 0 ? 0 : 1;
}
