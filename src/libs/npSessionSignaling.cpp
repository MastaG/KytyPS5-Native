#include "libs/npSessionSignaling.h"

#include "common/logging/log.h"
#include "libs/errno.h"
#include "libs/libs.h"

#include <cinttypes>
#include <mutex>
#include <set>

namespace Libs::NpSessionSignaling {

LIB_NAME("NpSessionSignaling", "NpSessionSignaling");

namespace {

// Read in firmware 13.60 by Project Ariel (its notes); the limit's own from another emulator. How many contexts a console allows is not
// known: 64 is only our bound.
constexpr int    ERROR_INVALID_ARGUMENT  = static_cast<int>(0x80553303u);
constexpr int    ERROR_CONTEXT_LIMIT     = static_cast<int>(0x80553307u);
constexpr int    ERROR_CONTEXT_NOT_FOUND = static_cast<int>(0x80553308u);
constexpr size_t MAX_CONTEXTS            = 64;

std::mutex         g_mutex;
std::set<uint32_t> g_contexts;
uint32_t           g_last_context = 0;
uint32_t           g_last_request = 0;

} // namespace

int KYTY_SYSV_ABI Initialize(const void* param) {
	PRINT_NAME();
	LOGF("\t param = 0x%016" PRIx64 "\n", reinterpret_cast<uint64_t>(param));
	return OK;
}

int KYTY_SYSV_ABI Terminate() {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	g_contexts.clear();
	return OK;
}

int KYTY_SYSV_ABI CreateContext2(const void* param, uint32_t* context) {
	PRINT_NAME();
	if (param == nullptr || context == nullptr) {
		return ERROR_INVALID_ARGUMENT;
	}
	std::scoped_lock lock(g_mutex);
	if (g_contexts.size() >= MAX_CONTEXTS) {
		return ERROR_CONTEXT_LIMIT;
	}
	*context = ++g_last_context;
	g_contexts.insert(*context);
	return OK;
}

int KYTY_SYSV_ABI DestroyContext(uint32_t context) {
	PRINT_NAME();
	std::scoped_lock lock(g_mutex);
	return g_contexts.erase(context) != 0 ? OK : ERROR_CONTEXT_NOT_FOUND;
}

// A request that is never answered. An error here makes one title give up its whole start, and none waits for the callback. The context is
// not looked up: the older CreateContext is not implemented, so a title that uses it has no id of ours.
int KYTY_SYSV_ABI RequestPrepare(uint32_t /*context*/, uint32_t* request) {
	PRINT_NAME();
	if (request == nullptr) {
		return ERROR_INVALID_ARGUMENT;
	}
	std::scoped_lock lock(g_mutex);
	*request = ++g_last_request;
	return OK;
}

// No address (0.0.0.0) and no NAT type. An error is worse: one title then binds its socket to 255.255.255.255 and loses it.
int KYTY_SYSV_ABI GetLocalNetInfo(uint32_t /*context*/, LocalNetInfo* info) {
	PRINT_NAME();
	if (info == nullptr) {
		return ERROR_INVALID_ARGUMENT;
	}
	*info = {};
	return OK;
}

} // namespace Libs::NpSessionSignaling
