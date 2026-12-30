#include "common/standstill.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <utility>

namespace Common {
namespace {

std::optional<uint64_t> ReadFullStallUs() {
	std::FILE* file = std::fopen("/proc/pressure/memory", "r");
	if (file == nullptr) {
		return std::nullopt; // (another system, or a kernel without it)
	}
	char         text[320];
	const size_t bytes = std::fread(text, 1, sizeof(text), file);
	std::fclose(file);
	return FullStallUs({text, bytes});
}

} // namespace

std::optional<uint64_t> FullStallUs(std::string_view pressure) { // "full avg10=0.00 avg60=0.00 avg300=0.00 total=23345819"
	constexpr std::string_view key  = "total=";
	const size_t               full = pressure.find("full ");
	const size_t               at   = full == std::string_view::npos ? full : pressure.find(key, full);
	if (at == std::string_view::npos) {
		return std::nullopt;
	}
	uint64_t us = 0;
	return std::from_chars(pressure.data() + at + key.size(), pressure.data() + pressure.size(), us).ec == std::errc {} ? std::optional(us) : std::nullopt;
}

bool Standstill::Explains(double waited_ms) const {
	return std::max(full_stall_ms, late_ms) * 2 > waited_ms;
}

StandstillWatch::StandstillWatch(std::function<std::optional<uint64_t>()> read_full_us)
    : m_read(read_full_us ? std::move(read_full_us) : ReadFullStallUs) {}

void StandstillWatch::Begin(uint64_t now_us) {
	if (!m_read_at || now_us - *m_read_at >= KEEP_US) {
		m_read_at = now_us;
		m_full_us = m_read();
	}
	m_full_at_begin_us = m_full_us;
	m_began_us         = now_us;
	m_late_us          = 0;
}

void StandstillWatch::Look(uint64_t now_us, uint64_t planned_us) {
	m_late_us += now_us > planned_us ? now_us - planned_us : 0;
}

Standstill StandstillWatch::Since(uint64_t now_us) {
	m_read_at = now_us;
	m_full_us = m_read();
	Standstill since;
	since.late_ms = static_cast<double>(m_late_us) / 1e3;
	if (m_full_us && m_full_at_begin_us && *m_full_us > *m_full_at_begin_us) {
		// (no more than the wait: the reading at its begin can be a little older)
		since.full_stall_ms = static_cast<double>(std::min(*m_full_us - *m_full_at_begin_us, now_us - m_began_us)) / 1e3;
	}
	return since;
}

} // namespace Common
