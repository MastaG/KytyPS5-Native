#ifndef EMULATOR_SRC_LIBS_NPSESSIONSIGNALING_H_
#define EMULATOR_SRC_LIBS_NPSESSIONSIGNALING_H_

#include "common/abi.h"

#include <cstdint>

// Connections between the players of an online session (sceNpSessionSignaling). There is no session here: what a title does when it starts
// gets the answers of a console that has not met anyone, and no callback ever comes.
namespace Libs::NpSessionSignaling {

// What GetLocalNetInfo fills, as three titles read it (their code, 2026-12-25).
struct LocalNetInfo {
	uint32_t local_address;  // IPv4
	uint32_t mapped_address; // IPv4; which of the two is which is not certain
	int32_t  nat_type;
	uint32_t reserved;
};

int KYTY_SYSV_ABI Initialize(const void* param);
int KYTY_SYSV_ABI Terminate();
int KYTY_SYSV_ABI CreateContext2(const void* param, uint32_t* context);
int KYTY_SYSV_ABI DestroyContext(uint32_t context);
int KYTY_SYSV_ABI RequestPrepare(uint32_t context, uint32_t* request);
int KYTY_SYSV_ABI GetLocalNetInfo(uint32_t context, LocalNetInfo* info);

} // namespace Libs::NpSessionSignaling

#endif // EMULATOR_SRC_LIBS_NPSESSIONSIGNALING_H_
