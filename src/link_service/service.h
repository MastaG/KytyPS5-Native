#ifndef EMULATOR_SRC_LINK_SERVICE_SERVICE_H_
#define EMULATOR_SRC_LINK_SERVICE_SERVICE_H_

#include <cstdint>

// `kyty_emulator --link-service`: KytyLink's service (docs/KYTYLINK.md, docs/SERVICE.md of the library). It is there when no title runs, has the door for apps, shows them this machine's
// titles, and starts and closes one. A program of the user's, by the unit kytylink.service that the Decky plugin makes. Nothing of the graphics card, and no thread of the emulator's.
namespace Libs::LinkService {

// Until it is ended from outside (SIGTERM), or its own file is another one. The program's status. A build without KytyLink says so and gives 1.
// `closes_us`: how long a title may take to close before it "does not answer"; 0: as the library has it. For a test, which does not wait for that.
int Main(uint64_t closes_us = 0);

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_SERVICE_H_
