#include "graphics/picture/framegen/dumpNumber.h"
#include "picture/check.h"

#include <algorithm>
#include <thread>
#include <vector>

#include <stdlib.h>
#include <unistd.h>

using Picture::FrameGen::ClaimDumpNumber;

PICTURE_TEST(DumpNumbers) {
	char              folder[] = "/tmp/kyty-dump-number-XXXXXX";
	const std::string dir      = mkdtemp(folder);
	const auto        name     = [](int n) { return "a-" + std::to_string(n); };
	CHECK(ClaimDumpNumber(dir, name) == 0 && ClaimDumpNumber(dir, name) == 1);
	CHECK(ClaimDumpNumber(dir, [](int n) { return "b-" + std::to_string(n); }) == 0);

	std::vector<int>         taken(8); // everybody at once: each another one
	std::vector<std::thread> all;
	for (int& n: taken) all.emplace_back([&] { n = ClaimDumpNumber(dir, name); });
	for (auto& t: all) t.join();
	std::sort(taken.begin(), taken.end());
	CHECK(taken == (std::vector<int> {2, 3, 4, 5, 6, 7, 8, 9}));

	for (int n = 0; n < 10; n++) unlink((dir + "/" + name(n)).c_str());
	unlink((dir + "/b-0").c_str());
	CHECK(rmdir(dir.c_str()) == 0);
	CHECK(ClaimDumpNumber(dir, name) == -1); // no such folder
}
