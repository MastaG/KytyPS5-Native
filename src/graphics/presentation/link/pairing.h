#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PAIRING_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PAIRING_H_

#include "common/common.h"
#include "graphics/presentation/link/linkedDevices.h"
#include "graphics/presentation/link/settings.h"
#include "session/hostPairing.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace Libs::Link {

// Who may connect: the devices that are paired, and new ones, which get in by a code on the TV. The library does it (session/hostPairing.h); here is whether new ones may
// ask, what the menu and the TV show of it, and that one program at a time has the files: whoever writes them holds a lock on their folder (flock). While this one
// does, the Decky plugin asks here (control.h) and leaves them alone.
//
// Any thread. The library's door calls the PairingScreen half, which only notes what is to be seen: the overlay draws it with the next frame.
class Pairing final: private KytyLink::PairingScreen {
public:
	explicit Pairing(const Settings& settings);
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
	void                                    TurnAway();

private:
	void ShowCode(const char* code, const char* device, uint32_t seconds) override;
	void TakeAway(KytyLink::CodeGone why) override;
	void Paired(const KytyLink::KnownDevice& device) override;
	void Unpaired(const KytyLink::KnownDevice& device) override;

	void               Changed();     // with m_mutex: the library, the overlay and the menu hear of it
	[[nodiscard]] bool IsFull() const;
	void               Wake() const;
	void               Main();        // m_thread: the lock runs out, what the plugin asks, what the menu wants written, and AlsoWaitFor

	const Settings        m_settings;
	KytyLink::HostPairing m_library;

	std::mutex m_use;         // for the files: as long as one is changed, and until they are given up
	int        m_folder = -1; // with the lock; -1: the files are not ours

	mutable std::mutex m_mutex; // for these
	bool               m_let     = false; // new devices may ask: what the file says
	bool               m_locked  = false; // as of the last Changed
	std::string        m_code, m_device, m_by_secret;
	bool               m_saved = true; // the same
	bool               m_runs  = false; // m_thread
	bool               m_over  = false;
	std::vector<std::string> m_to_unpair; // m_thread is to do it
	std::optional<bool>      m_to_let;    // the same: LetAsk

	const int   m_wake; // stays: the menu may still call after End
	int         m_control = -1;
	int                   m_also = -1; // AlsoWaitFor
	std::function<void()> m_then;
	std::thread m_thread;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_PAIRING_H_
