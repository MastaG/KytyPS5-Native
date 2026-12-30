// Which choices stopped running as asked since the start, as Kyty's parts report them.
#pragma once
#include "graphics/picture/control/fallbacks.h"

#include <mutex>
#include <string>
#include <vector>

namespace Picture::Control {

class FallbackStore { // any thread
public:
	// One a row: a newer report replaces the older. At most kMaxFallbacks: the oldest goes. Source "kyty".
	// A change writes one line to stderr and raises Revision; a repeated report does neither.
	void Report(const std::string& row, const std::string& asked, const std::string& running, const std::string& why, bool waits = false, bool keeps = false);
	void Clear(const std::string& row); // the row runs as asked again

	[[nodiscard]] std::vector<Fallback> All() const; // oldest first
	[[nodiscard]] unsigned              Revision() const;

private:
	mutable std::mutex    m_mutex;
	std::vector<Fallback> m_all;
	unsigned              m_revision = 0;
};

// The one of this run of Kyty, read by the Home menu and the plan file, and the short way to it for the parts that report.
FallbackStore& RunningFallbacks();
void           ReportFallback(const std::string& row, const std::string& asked, const std::string& running, const std::string& why,
                              bool waits = false, bool keeps = false);
void           ClearFallback(const std::string& row);

} // namespace Picture::Control
