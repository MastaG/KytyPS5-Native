// What a title gets from sceNpSessionSignaling when it starts: every success comes with its value.
#include "libs/npSessionSignaling.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace Loader::Timer {
double GetTimeMs() {
	return 0.0;
}
} // namespace Loader::Timer

namespace {
using namespace Libs::NpSessionSignaling;
constexpr int INVALID = static_cast<int>(0x80553303u), LIMIT = static_cast<int>(0x80553307u), NOT_FOUND = static_cast<int>(0x80553308u);

void Check(bool value, const char* text) {
	if (!value) {
		std::fprintf(stderr, "NpSessionSignalingTests: %s\n", text);
		std::abort();
	}
}
} // namespace

int main() {
	const char param[56] {};
	uint32_t   first = 0, second = 0, request = 0, other = 0;
	Check(Initialize(param) == 0, "start");
	Check(CreateContext2(param, nullptr) == INVALID && CreateContext2(nullptr, &first) == INVALID && first == 0, "no context without arguments");
	Check(CreateContext2(param, &first) == 0 && CreateContext2(param, &second) == 0 && first != 0 && second != 0 && first != second, "contexts");
	Check(RequestPrepare(first, &request) == 0 && RequestPrepare(second, &other) == 0 && request != 0 && other != 0 && request != other, "requests");
	Check(RequestPrepare(99, &other) == 0 && other > request && RequestPrepare(first, nullptr) == INVALID, "a context of the older call");

	struct {
		LocalNetInfo info;
		uint32_t     after;
	} net;
	std::memset(&net, 0xee, sizeof(net));
	Check(sizeof(LocalNetInfo) == 16 && GetLocalNetInfo(first, &net.info) == 0 && net.info.local_address == 0 && net.info.mapped_address == 0 &&
	          net.info.nat_type == 0 && net.info.reserved == 0 && net.after == 0xeeeeeeeeu, "the network's record is filled, 16 bytes");
	Check(GetLocalNetInfo(first, nullptr) == INVALID, "no record");

	Check(DestroyContext(first) == 0 && DestroyContext(first) == NOT_FOUND, "a context ends once");
	Check(Terminate() == 0 && DestroyContext(second) == NOT_FOUND && Terminate() == 0, "the end takes them all");
	for (int i = 0; i < 64; i++) Check(CreateContext2(param, &first) == 0, "up to the bound");
	Check(CreateContext2(param, &first) == LIMIT && DestroyContext(first) == 0 && CreateContext2(param, &first) == 0, "the bound");
	std::puts("NpSessionSignalingTests: passed");
}
