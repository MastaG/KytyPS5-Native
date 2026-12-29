#ifndef EMULATOR_SRC_LINK_SERVICE_SERVICE_H_
#define EMULATOR_SRC_LINK_SERVICE_SERVICE_H_

// `kyty_emulator --link-service`: KytyLink's service (docs/KYTYLINK.md, docs/SERVICE.md of the library). It is there when no title runs, has the door for apps, shows them this machine's
// titles, and starts and closes one. A program of the user's, by the unit kytylink.service that the Decky plugin makes. Nothing of the graphics card, and no thread of the emulator's.
namespace Libs::LinkService {

// Until it is ended from outside (SIGTERM), or its own file is another one. The program's status. A build without KytyLink says so and gives 1.
int Main();

} // namespace Libs::LinkService

#endif // EMULATOR_SRC_LINK_SERVICE_SERVICE_H_
