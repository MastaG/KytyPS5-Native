#include "graphics/picture/control/fallbackStore.h"

#include <algorithm>
#include <cstdio>

namespace Picture::Control {

namespace {
auto FindRow(std::vector<Fallback>& all, const std::string& row) {
	return std::find_if(all.begin(), all.end(), [&](const Fallback& f) { return f.row == row; });
}
} // namespace

void FallbackStore::Report(Fallback f) {
	f.source = "kyty";
	{
		std::scoped_lock lock(m_mutex);
		if (const auto it = FindRow(m_all, f.row); it != m_all.end()) {
			if (*it == f) return;
			m_all.erase(it);
		}
		if (m_all.size() >= kMaxFallbacks) m_all.erase(m_all.begin());
		m_all.push_back(f);
		m_revision++;
	}
	std::fprintf(stderr, "[image] fallback %s: asked %s, running %s%s%s (%s)\n", f.row.c_str(), f.asked.c_str(), f.running.empty() ? "nothing" : f.running.c_str(),
	             f.why.empty() ? "" : ": ", f.why.c_str(), StateKey(f.state));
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
void ReportFallback(const std::string& row, const Shortfall& s) {
	RunningFallbacks().Report(AsFallback(row, s));
}
void ClearFallback(const std::string& row) {
	RunningFallbacks().Clear(row);
}

} // namespace Picture::Control
