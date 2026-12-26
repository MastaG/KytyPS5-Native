#include "loader/timeStep.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string_view>

namespace Loader::TimeStep {

namespace {

bool ReadBytes(const std::string& text, std::vector<int16_t>* out) {
	const auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1); };
	for (size_t i = 0; i < text.size(); i += 3) {
		if (i + 2 > text.size() || (i + 2 < text.size() && text[i + 2] != ' ')) return false;
		if (text.compare(i, 2, "??") == 0) {
			out->push_back(-1);
			continue;
		}
		const int hi = digit(text[i]);
		const int lo = digit(text[i + 1]);
		if (hi < 0 || lo < 0) return false;
		out->push_back(static_cast<int16_t>(hi * 16 + lo));
	}
	return !out->empty();
}

} // namespace

std::optional<Place> ReadPlace(const std::filesystem::path& title_defaults, std::string* problem) {
	std::ifstream in(title_defaults, std::ios::binary);
	const auto    root = nlohmann::json::parse(in, nullptr, false);
	if (!root.is_object()) {
		*problem = "the file is not a JSON object";
		return {};
	}
	const auto entry = root.find("time_step");
	if (entry == root.end()) return {};
	Place place;
	if (!entry->is_object() || !entry->contains("find") || !(*entry)["find"].is_string() ||
	    !ReadBytes((*entry)["find"].get<std::string>(), &place.find)) {
		*problem = "\"find\" is not bytes like \"c7 05 ?? 3e\"";
		return {};
	}
	// Eight known bytes in a row at least: the search goes by them, and fewer are everywhere.
	size_t run = 0, longest = 0;
	for (const int16_t b: place.find) longest = std::max(longest, run = b < 0 ? 0 : run + 1);
	if (longest < 8) {
		*problem = "\"find\" has no 8 known bytes in a row";
		return {};
	}
	const auto at = entry->find("address_at");
	if (at == entry->end() || !at->is_number_unsigned() || at->get<uint64_t>() > place.find.size()) {
		*problem = "\"address_at\" is not a place in \"find\" or right behind it";
		return {};
	}
	place.address_at = at->get<size_t>();
	return place;
}

std::optional<uint64_t> FindNumber(const uint8_t* image, const std::vector<Part>& parts, const Place& place, std::string* problem) {
	// The longest run of known bytes is what is searched for, the rest is compared where it is.
	size_t run_at = 0, run = 0;
	for (size_t i = 0, start = 0; i < place.find.size(); i++) {
		if (place.find[i] < 0) {
			start = i + 1;
		} else if (i + 1 - start > run) {
			run_at = start;
			run    = i + 1 - start;
		}
	}
	std::string known;
	for (size_t i = 0; i < run; i++) known.push_back(static_cast<char>(place.find[run_at + i]));
	const size_t          length = std::max(place.find.size(), place.address_at + 4);
	int                   count  = 0;
	std::optional<uint64_t> number;
	for (const Part& part: parts) {
		if (!part.code || known.empty() || part.bytes < length) continue;
		const std::string_view code(reinterpret_cast<const char*>(image + part.at), part.bytes);
		for (size_t hit = code.find(known); hit != std::string_view::npos; hit = code.find(known, hit + 1)) {
			if (hit < run_at || hit - run_at + length > part.bytes) continue;
			const uint8_t* bytes = image + part.at + hit - run_at;
			bool           same  = true;
			for (size_t i = 0; i < place.find.size() && same; i++) same = place.find[i] < 0 || bytes[i] == place.find[i];
			if (!same) continue;
			count++;
			int32_t away = 0;
			std::memcpy(&away, bytes + place.address_at, 4);
			number = part.at + hit - run_at + place.address_at + 4 + static_cast<int64_t>(away);
		}
	}
	if (count != 1) {
		*problem = "its bytes are in the code " + std::to_string(count) + " times, not once";
		return {};
	}
	const bool good = *number % 4 == 0 && std::any_of(parts.begin(), parts.end(), [&](const Part& p) {
		                  return p.write && *number >= p.at && p.bytes >= 4 && *number - p.at <= p.bytes - 4;
	                  });
	if (!good) {
		*problem = "the address found is not a number's that the game can write";
		return {};
	}
	return number;
}

Smallest::Change Smallest::Keep(double frame) {
	if (m_bad) return Change::None;
	constexpr auto   low = std::bit_cast<uint32_t>(kLow);
	std::atomic_ref  number(*m_number);
	uint32_t         now = number.load(std::memory_order_relaxed);
	if (now != low) {
		const auto own = std::bit_cast<float>(now);
		if (!(own >= kOwnLeast && own <= kOwnMost)) {
			m_bad = true;
			return Change::NotANumber;
		}
		m_own = now;
	}
	if (m_own == 0) return Change::None; // it was as low before Kyty came: a patch of the player's
	// A frame may be as short as the game's own rate has it: 59.94 Hz and rounding are no more frames than that.
	const bool want = frame > 0.0 && frame < static_cast<double>(Own()) * 0.97;
	if (const uint32_t to = want ? low : m_own; to != now) {
		// The game's own write, if it comes in between, is seen the next time.
		number.compare_exchange_strong(now, to, std::memory_order_relaxed);
	}
	if (want == m_low) return Change::None;
	m_low = want;
	return want ? Change::Lowered : Change::GivenBack;
}

} // namespace Loader::TimeStep
