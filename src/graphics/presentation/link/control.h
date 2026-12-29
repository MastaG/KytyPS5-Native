#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_CONTROL_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_CONTROL_H_

#include "graphics/presentation/link/linkedDevices.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// How the Decky plugin works the running Kyty's list of devices: a socket in KytyLink's folder, which only this user and root can reach. A connection is one question
// and one answer, each one packet of text (SOCK_SEQPACKET). While no Kyty holds the folder's lock (pairing.h) the plugin takes it and changes the file itself. It is
// KytyLink's service that has the lock when there is one (link_service/service.h), and a title asks it in the same way (atService.h).
//
//   list, new allowed, new blocked, turn-away, unpair <id>, starts <id> allowed, starts <id> blocked, watch, told
//
// The answer is what there is after it, never the code itself, which is on the TV alone:
//
//   KytyLink 1
//   new allowed | blocked | full        whether new devices may ask for a code
//   guessed                             it was blocked by itself, for there were too many wrong codes. Else the line is not there
//   asks <name>                         there is a code on the TV, for this one. Else the line is not there
//   device <id or -> <0 or 1> <days> <name>   connected or not; days as in LinkedDevice. In the menu's order
//   watch-only <id>                     a line for each of these that may not start and close titles
//   not-saved                           one that was unpaired is still in the file, which cannot be written now. Else the line is not there
//   end
//
// or, when it could not be done, "KytyLink 1", "error <why>", "end".
//
// `watch` keeps the connection: the answer comes at once, and again at each change, a packet each. Here alone, behind `asks`, is a line "code <six digits>": whoever says `watch`
// promises to show the code to the player. MOST_WATCHERS at most.
//
// `told`: whoever sees `guessed` for the first time and has a screen asks this before he tells the player. One alone gets the usual answer, and tells him; for all others, and at every later start, it is
// an error. So he reads it once for each time that it comes.
namespace Libs::Link {
class Pairing;
} // namespace Libs::Link

namespace Libs::Link::Control {

// -1: it cannot, and `why` says it.
int  Listen(const std::string& folder, std::string& why);
void Remove(const std::string& folder);
inline constexpr size_t MOST_WATCHERS = 4;
// The next one that has called. Waits for its question for a moment and no longer. The connection of one that wants to watch, which is the caller's from then on, or -1.
[[nodiscard]] int         Serve(int listening, Pairing& pairing);
[[nodiscard]] std::string Answer(Pairing& pairing, std::string_view question);

// What all answers say but the errors.
struct State {
	std::vector<LinkedDevice> devices;
	NewDevices                now;

	bool operator==(const State&) const = default;
};
[[nodiscard]] std::string TextOf(const State& state, bool with_code);

// The other end. -1: nobody answers there.
[[nodiscard]] int                  Call(const std::string& folder);
[[nodiscard]] std::optional<State> Read(std::string_view answer, std::string& error);

} // namespace Libs::Link::Control

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_CONTROL_H_
