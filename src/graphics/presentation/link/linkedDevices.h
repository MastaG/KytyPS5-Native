#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_LINKEDDEVICES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_LINKEDDEVICES_H_

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

// The devices that are linked with this machine and how new ones are, for Kyty's menu, its overlay and the Decky plugin (control.h). No types of the library.
namespace Libs::Link {

struct LinkedDevice {
	std::string id;   // to unpair it by; empty: it came in by the secret file and is paired with nothing
	std::string name; // it chose that itself
	bool        connected = false;
	int         days      = -1; // so many midnights ago it was there; 0: today, below that: not known
	bool        may_start = true; // start and close titles from there, and end the title in Kyty's menu. It plays all the same

	bool operator==(const LinkedDevice&) const = default;
};

// The one that is connected first, then the others by name.
[[nodiscard]] std::vector<LinkedDevice> LinkedDevices();
// It is not let in any more, and goes if it is connected. It is off the list at once; the file is written by another thread, and NewDevices::unsaved says when that
// could not be done.
void Unpair(const std::string& id);

struct NewDevices {
	// Ask for a code. Full: the list has no room for one more. A device that is locked because of its wrong codes is no matter of this: the library tells it so.
	enum class May : uint8_t { Blocked, Allowed, Full };
	May         may     = May::Blocked;
	std::string code;        // on the TV now, six digits; empty: none
	std::string device;      // what the one that asked for it calls itself. A stranger can call himself anything
	bool        secret  = false; // who has the secret file gets in, too
	bool        unsaved = false; // a device that was unpaired is still in the file, which cannot be written now: it would be back with the next start
	bool        guessed = false; // Blocked by itself, for there were too many wrong codes (KytyLink::HostPairing)

	bool operator==(const NewDevices&) const = default;
};
[[nodiscard]] NewDevices GetNewDevices();
// New devices may ask for a code, from now on and with every title, or not any more: then one that is on the TV goes. The file is written by another thread; when that
// cannot be done it stays as it was, and the TV says so.
void LetAsk(bool on);
// The player does not want the code that is on the TV: it goes, and the device that asked for it is not heard for ten minutes.
void TurnAway();
// There is a code: the overlay is drawn. Asked for each frame.
inline std::atomic<bool> g_code_shown {false};

[[nodiscard]] inline std::string SeenText(const LinkedDevice& device) {
	return device.connected ? "Connected" : device.days < 0 ? "-" : device.days == 0 ? "Today" : device.days == 1 ? "Yesterday" : std::to_string(device.days) + " days ago";
}

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_LINKEDDEVICES_H_
