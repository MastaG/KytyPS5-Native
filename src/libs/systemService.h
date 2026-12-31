#ifndef EMULATOR_LIBS_SYSTEMSERVICE_H_
#define EMULATOR_LIBS_SYSTEMSERVICE_H_

#include <cstdint>

namespace Libs::SystemService {

constexpr int32_t SYSTEM_SERVICE_EVENT_ENTITLEMENT_UPDATE = 0x10000003;
// The player wants to look straight ahead from where the head is now. The title does that itself, with sceVrTracker2ResetLocalCoordinate for one.
// PPSA01556 takes this number for it; PPSA12507 and PPSA01317 have a case for it.
constexpr int32_t SYSTEM_SERVICE_EVENT_RESET_VR_POSITION  = 0x1000000a;
constexpr int32_t SYSTEM_SERVICE_EVENT_GAME_INTENT        = 0x10000017;

void NotifyEvent(int32_t event_type);

} // namespace Libs::SystemService

#endif
