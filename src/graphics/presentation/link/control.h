#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_CONTROL_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_CONTROL_H_

#include <string>
#include <string_view>

// How the Decky plugin works the running Kyty's list of devices: a socket in KytyLink's folder, which only this user and root can reach. A connection is one question
// and one answer, each one packet of text (SOCK_SEQPACKET). While no Kyty holds the folder's lock (pairing.h) the plugin takes it and changes the file itself.
//
//   list, new allowed, new blocked, turn-away, unpair <id>
//
// The answer is what there is after it, never the code itself, which is on the TV alone:
//
//   KytyLink 1
//   new allowed | blocked | full        whether new devices may ask for a code
//   new locked <seconds since 1970>     nobody gets one until then, because of too many wrong ones
//   asks <name>                         there is a code on the TV, for this one. Else the line is not there
//   device <id or -> <0 or 1> <days> <name>   connected or not; days as in LinkedDevice. In the menu's order
//   not-saved                           one that was unpaired is still in the file, which cannot be written now. Else the line is not there
//   end
//
// or, when it could not be done, "KytyLink 1", "error <why>", "end".
namespace Libs::Link {
class Pairing;
} // namespace Libs::Link

namespace Libs::Link::Control {

// -1: it cannot, and `why` says it.
int  Listen(const std::string& folder, std::string& why);
void Remove(const std::string& folder);
// The next one that has called. Waits for its question for a moment and no longer.
void                      Serve(int listening, Pairing& pairing);
[[nodiscard]] std::string Answer(Pairing& pairing, std::string_view question);

} // namespace Libs::Link::Control

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_CONTROL_H_
