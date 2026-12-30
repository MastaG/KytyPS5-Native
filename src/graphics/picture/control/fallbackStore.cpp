#include "graphics/picture/control/fallbackStore.h"

#include <algorithm>
#include <cstdio>

namespace Picture::Control {

namespace {
auto FindRow(std::vector<Fallback>& all, const std::string& row) {
	return std::find_if(all.begin(), all.end(), [&](const Fallback& f) { return f.row == row; });
}
} // namespace

void FallbackStore::Report(const std::string& row, const std::string& asked, const std::string& running, const std::string& why, bool waits, bool keeps) {
	{
		std::scoped_lock lock(m_mutex);
		if (const auto it = FindRow(m_all, row); it != m_all.end()) {
			if (it->asked == asked && it->running == running && it->why == why && it->waits == waits && it->keeps == keeps) return;
			m_all.erase(it);
		}
		if (m_all.size() >= kMaxFallbacks) m_all.erase(m_all.begin());
		m_all.push_back({row, asked, running, why, "kyty", waits, keeps});
		m_revision++;
	}
	std::fprintf(stderr, "[image] fallback %s: asked %s, running %s%s%s%s\n", row.c_str(), asked.c_str(), running.c_str(),
	             why.empty() ? "" : ": ", why.c_str(), waits ? " (waits)" : "");
}

void FallbackStore::Clear(const std::string& row) {
	{
		std::scoped_lock lock(m_mutex);
		const auto       it = FindRow(m_all, row);
		if (it == m_all.end()) return;
		m_all.erase(it);
		m_revision++;
	}
	std::fprintf(stderr, "[image] fallback %s: runs as asked again\n", row.c_str());
}

std::vector<Fallback> FallbackStore::All() const {
	std::scoped_lock lock(m_mutex);
	return m_all;
}
unsigned FallbackStore::Revision() const {
	std::scoped_lock lock(m_mutex);
	return m_revision;
}

FallbackStore& RunningFallbacks() {
	// Never destroyed: a game may end the process with exit(), and the present thread still reports while the exit handlers run.
	static FallbackStore& store = *new FallbackStore;
	return store;
}
void ReportFallback(const std::string& row, const std::string& asked, const std::string& running, const std::string& why, bool waits, bool keeps) {
	RunningFallbacks().Report(row, asked, running, why, waits, keeps);
}
void ClearFallback(const std::string& row) {
	RunningFallbacks().Clear(row);
}

} // namespace Picture::Control
