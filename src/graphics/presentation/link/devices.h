#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_DEVICES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_DEVICES_H_

#include "common/common.h"
#include "graphics/presentation/link/linkedDevices.h"
#include "transport/devices.h"

#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Libs::Link {

// Who is paired: the library's list in `folder`/devices. And beside it, in `folder`/seen, what only the menu shows of them: what they are and when they were here last.
class Devices {
public:
	explicit Devices(const std::string& folder): m_known(std::filesystem::path(folder) / "devices"), m_seen(std::filesystem::path(folder) / "seen") {}
	KYTY_CLASS_NO_COPY(Devices);

	// Any thread. `key`: none: it came in by the secret.
	void                                    Came(const std::optional<KytyLink::PublicKey>& key, const std::string& name, const std::string& kind, int64_t now_s);
	void                                    Gone(int64_t now_s);
	[[nodiscard]] std::vector<LinkedDevice> List();
	enum class Removed { No, Yes, Connected }; // Connected: and it is here now, for the caller to send away. No: `why` says it
	Removed Remove(const std::string& id, std::string& why);

private:
	struct Seen {
		int64_t     at_s = 0;
		std::string kind;
	};
	std::map<std::string, Seen> ReadSeen() const;
	void                        WriteSeen(const std::map<std::string, Seen>& seen) const;
	void                        Note(int64_t now_s);

	const std::filesystem::path m_known, m_seen;
	std::mutex                  m_mutex; // for the files and this
	std::optional<LinkedDevice> m_here;
};

} // namespace Libs::Link

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_LINK_DEVICES_H_
