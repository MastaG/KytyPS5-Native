#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PAIRING_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PAIRING_H_

#include "common/common.h"
#include "graphics/presentation/link/linkedDevices.h"
#include "graphics/presentation/link/settings.h"
#include "session/hostPairing.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace Libs::Link {

// Whether new devices may ask for a code, as the file `new-devices` keeps it from one program and one start of the machine to the next. The Decky plugin reads and writes it as well (main.py,
// LINK_NEW). In it is one of these:
//
//   allowed                   nothing else is known; the same as no file
//   allowed, wrong <1 to 99>  so many wrong codes since the last right one, or since the player has allowed new devices
//   blocked                   by the player
//   blocked, guessed          by itself, after too many wrong codes (KytyLink::PairingLimits::TOO_MANY_WRONG), and nobody has told the player yet
//   blocked, guessed, told    the same, and he was told
//
// each word in a line of its own. Anything else counts as blocked. It is allowed again by the player alone, and that begins the count anew.
struct Asking {
	bool     allowed = true;
	uint32_t wrong   = 0;
	bool     guessed = false;
	bool     told    = false;

	bool operator==(const Asking&) const = default;
};
[[nodiscard]] std::string           TextOf(const Asking& asking);
[[nodiscard]] std::optional<Asking> AskingFrom(std::string_view text); // nothing: it is of no use

// Whether this device may start titles, by the file in KytyLink's folder: for a program that has not got the files. Who has them asks Pairing::MayStart.
[[nodiscard]] bool MayStart(const std::string& folder, const KytyLink::PublicKey& device);

// Who may connect: the devices that are paired, and new ones, which get in by a code on the TV. The library does it (session/hostPairing.h); here is whether new ones may
// ask, what the menu and the TV show of it, and that one program at a time has the files: whoever writes them holds a lock on their folder (flock). While this one
// does, the Decky plugin asks here (control.h) and leaves them alone.
//
// The same in KytyLink's service (link_service/service.h), which has the files instead of the titles when it is there. It has no screen: whoever watches it by the socket shows the code
// (control.h, `watch`), and while nobody does no new device may ask.
//
// Any thread. The library's door calls the PairingScreen half, which only notes what is to be seen: the overlay draws it with the next frame.
class Pairing final: private KytyLink::PairingScreen {
public:
	// `right_changed`: in the service: a device may start titles, or may not any more. Called by m_thread, after a word of whoever may say it.
	enum class For : uint8_t { Title, Service };
	explicit Pairing(const Settings& settings, For whom = For::Title, std::function<void()> right_changed = {});
	~Pairing();
	KYTY_CLASS_NO_COPY(Pairing);

	// Before Begin: m_thread, which sleeps nearly all the time, wakes up for this descriptor, too, and calls `then`, which reads what is there.
	void AlsoWaitFor(int fd, std::function<void()> then);
	// Before the session. False: the files cannot be used now, and `why` says it; it can be tried again. True when that was done already.
	bool Begin(const char* name, std::string& why);
	// After it. Then the files are another one's.
	void                                 End();
	[[nodiscard]] KytyLink::HostPairing& Library() { return m_library; }
	// The name of a device that has come by the secret, empty when it has gone.
	void BySecret(const std::string& name);

	[[nodiscard]] std::vector<LinkedDevice> List() const;
	// Writes the list: not for a thread that draws or has the window. False: `why` says it, also to the log.
	bool                                    Unpair(const std::string& id, std::string& why);
	// It is not on List any more, and m_thread does the rest.
	void                                    UnpairSoon(const std::string& id);
	[[nodiscard]] NewDevices                New() const;
	// Whether new devices may ask for a code. Writes the file, as Unpair does. False: it is as it was, `why` says so in a few words, and the log has the cause.
	bool                                    LetAsk(bool on, std::string& why);
	// m_thread does it, and says it on the TV when it could not.
	void                                    LetAskSoon(bool on);
	// New devices were blocked by itself, and whoever calls this is to tell the player. For one alone, and once for each time that it comes. False: `why` says that it is not so, or that he was told.
	bool                                    Tell(std::string& why);
	void                                    TurnAway();
	// Whether this device may start and close titles: it may until somebody has said otherwise. Kept by its key also when it is unpaired, so that it has not got the right back when it is
	// paired again.
	[[nodiscard]] bool                      MayStart(const KytyLink::PublicKey& device) const;
	// Writes the file, as Unpair does.
	bool                                    LetStart(const std::string& id, bool on, std::string& why);

private:
	void ShowCode(const char* code, const char* device, uint32_t seconds) override;
	void TakeAway(KytyLink::CodeGone why) override;
	void Paired(const KytyLink::KnownDevice& device) override;
	void Unpaired(const KytyLink::KnownDevice& device) override;
	void WrongCodes(uint32_t in_a_row) override;
	void Shut() override;

	void               Changed();     // with m_mutex: the library, the overlay, the menu and whoever watches hear of it
	void               Notice(const char* title, const char* text) const;
	void               TellWatchers(); // m_thread
	void               ReadWatchOnly(); // with m_mutex
	bool               Write(const Asking& asking); // with m_use
	bool               Keep();                      // the same: m_asking. False: m_thread tries it again
	[[nodiscard]] bool IsFull() const;
	void               Wake() const;
	void               Main();        // m_thread: what the plugin asks, what the menu wants written, and AlsoWaitFor

	const Settings        m_settings;
	const For                   m_for;
	const std::function<void()> m_right_changed;
	KytyLink::HostPairing m_library;

	std::mutex m_use;         // for the files: as long as one is changed, and until they are given up
	int        m_folder = -1; // with the lock; -1: the files are not ours

	mutable std::mutex m_mutex; // for these
	Asking             m_asking {.allowed = false};
	bool               m_unwritten = false; // it is not in the file yet
	std::string        m_code, m_device, m_by_secret;
	std::vector<std::string> m_watch_only; // by their ids: MayStart
	bool               m_nobody_starts = false; // the file with these is of no use
	bool               m_saved = true; // as of the last Changed
	bool               m_runs  = false; // m_thread
	bool               m_over  = false;
	std::vector<std::string> m_to_unpair; // m_thread is to do it
	std::optional<bool>      m_to_let;    // the same: LetAsk

	const int   m_wake; // stays: the menu may still call after End
	int         m_control = -1;
	int                   m_also = -1; // AlsoWaitFor
	std::function<void()> m_then;
	std::thread m_thread;

	struct Watcher {
		int         fd = -1;
		std::string said; // the last
	};
	std::vector<Watcher> m_watchers; // m_thread's
	std::atomic<size_t>  m_watched {0}; // so many
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PAIRING_H_
