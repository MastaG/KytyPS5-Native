#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_KEYBOARDKEYS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_KEYBOARDKEYS_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The on-screen keyboard without its picture: which keys there are, where they lie, where the focus goes and which part of the text is seen.
// gameMenu.cpp draws it (DrawKeyboardCard), systemOverlay.cpp gives it the player's presses.
namespace Libs::Graphics::Keyboard {

enum class Action : unsigned char { Type, Shift, Symbols, Delete, Newline, Cancel, Done };

struct Key {
	std::string label;
	Action      action = Action::Type;
	char16_t    types  = 0;    // Type
	float       x = 0, w = 0;  // within the row: 0..1
	bool        on = false;    // Shift that is on
	[[nodiscard]] float Middle() const { return x + w * 0.5f; }
};

struct Wanted {
	bool        number    = false; // digits only
	bool        keys      = true;  // false: a keyboard is connected and the title hides the keys; what ends the entry stays
	bool        shift     = false;
	bool        symbols   = false;
	bool        multiline = false;
	const char* done      = "Done";
	float       gap       = 0.01f; // between two keys, as a part of the row
};

using Rows = std::vector<std::vector<Key>>;

inline Rows Keys(const Wanted& want) {
	using namespace std::string_view_literals;
	static constexpr std::string_view LOWER[]   = {"1234567890"sv, "qwertyuiop"sv, "asdfghjkl"sv, "zxcvbnm"sv};
	static constexpr std::string_view UPPER[]   = {"1234567890"sv, "QWERTYUIOP"sv, "ASDFGHJKL"sv, "ZXCVBNM"sv};
	static constexpr std::string_view SYMBOLS[] = {"1234567890"sv, "!@#$%^&*()"sv, "-_=+/:?."sv};
	static constexpr std::string_view NUMBER[]  = {"123"sv, "456"sv, "789"sv, "-0."sv};

	Rows       rows;
	const auto typed = [&](const auto& of, size_t columns) {
		const float w = (1.0f - want.gap * static_cast<float>(columns - 1)) / static_cast<float>(columns);
		for (const auto line: of) {
			auto&       row  = rows.emplace_back();
			const auto  n    = static_cast<float>(line.size());
			const float left = (1.0f - n * w - (n - 1.0f) * want.gap) * 0.5f;
			for (size_t i = 0; i < line.size(); i++) {
				row.push_back({std::string(1, line[i]), Action::Type, static_cast<char16_t>(line[i]), left + static_cast<float>(i) * (w + want.gap), w});
			}
		}
	};
	struct Wide {
		Key   key;
		float share;
	};
	std::vector<Wide> last;
	if (want.keys) {
		if (want.number) {
			typed(NUMBER, 3);
		} else {
			if (want.symbols) {
				typed(SYMBOLS, 10);
			} else if (want.shift) {
				typed(UPPER, 10);
			} else {
				typed(LOWER, 10);
			}
			last.push_back({{"Shift", Action::Shift, 0, 0, 0, want.shift && !want.symbols}, 1.5f});
			last.push_back({{want.symbols ? "ABC" : "#+=", Action::Symbols}, 1.2f});
			last.push_back({{"Space", Action::Type, u' '}, 2.6f});
		}
		last.push_back({{"Delete", Action::Delete}, 1.6f});
		if (want.multiline) {
			last.push_back({{"New line", Action::Newline}, 1.9f});
		}
	}
	last.push_back({{"Cancel", Action::Cancel}, 1.6f});
	last.push_back({{want.done, Action::Done}, 1.6f});
	float all = 0.0f;
	for (const auto& k: last) all += k.share;
	const float room = 1.0f - want.gap * static_cast<float>(last.size() - 1);
	float       x    = 0.0f;
	auto&       row  = rows.emplace_back();
	for (auto& k: last) {
		k.key.x = x;
		k.key.w = room * k.share / all;
		x += k.key.w + want.gap;
		row.push_back(std::move(k.key));
	}
	return rows;
}

struct At {
	int  row = 0, column = 0;
	bool operator==(const At&) const = default;
};

inline const Key& KeyAt(const Rows& rows, At at) {
	const auto& row = rows[static_cast<size_t>(std::clamp(at.row, 0, static_cast<int>(rows.size()) - 1))];
	return row[static_cast<size_t>(std::clamp(at.column, 0, static_cast<int>(row.size()) - 1))];
}

inline std::optional<At> Find(const Rows& rows, Action action) {
	for (size_t r = 0; r < rows.size(); r++) {
		for (size_t c = 0; c < rows[r].size(); c++) {
			if (rows[r][c].action == action) return At {static_cast<int>(r), static_cast<int>(c)};
		}
	}
	return std::nullopt;
}

// One step from `at`: along the row, or to the key of the next row that is nearest. Both go round at the end. `at` may come from other rows
// (the letters have four, the signs three).
inline At Move(const Rows& rows, At at, int right, int down) {
	const int count = static_cast<int>(rows.size());
	at.row          = std::clamp(at.row, 0, count - 1);
	const int wide  = static_cast<int>(rows[static_cast<size_t>(at.row)].size());
	at.column       = ((std::clamp(at.column, 0, wide - 1) + right) % wide + wide) % wide;
	if (down == 0) return at;
	const float from = rows[static_cast<size_t>(at.row)][static_cast<size_t>(at.column)].Middle();
	at.row           = ((at.row + down) % count + count) % count;
	const auto& to   = rows[static_cast<size_t>(at.row)];
	at.column        = static_cast<int>(std::min_element(to.begin(), to.end(), [from](const Key& a, const Key& b) { return std::abs(a.Middle() - from) < std::abs(b.Middle() - from); }) -
                                 to.begin());
	return at;
}

// The part of a text that is seen in `lines` lines of `room`, with the caret (the place before the character `caret`) in it. `width` has each
// character's width, 0 a line break; `space` says which of them are spaces, where a line may end. One line slides along the text; more of
// them are filled, and the last ones up to the caret's are seen.
struct Line {
	size_t begin = 0, end = 0;
	bool   operator==(const Line&) const = default;
};
inline std::vector<Line> Seen(const std::vector<float>& width, size_t caret, float room, size_t lines, const std::vector<bool>& space = {}) {
	caret = std::min(caret, width.size());
	if (lines <= 1) {
		float  used  = 0.0f;
		size_t begin = caret, end = caret;
		while (begin > 0 && used + width[begin - 1] <= room) used += width[--begin];
		while (end < width.size() && used + width[end] <= room) used += width[end++];
		return {{begin, end}};
	}
	std::vector<Line> all {{0, 0}};
	float             used = 0.0f;
	for (size_t i = 0; i < width.size(); i++) {
		if (used > 0.0f && used + width[i] > room) {
			// The word goes to the next line whole, unless it began this one.
			size_t word = i;
			while (word > all.back().begin && !(word - 1 < space.size() && space[word - 1])) word--;
			if (word == all.back().begin) word = i;
			all.back().end = word;
			all.push_back({word, word});
			used = 0.0f;
			for (size_t k = word; k < i; k++) used += width[k];
		}
		used += width[i];
		all.back().end = i + 1;
		if (width[i] == 0.0f) {
			all.push_back({i + 1, i + 1});
			used = 0.0f;
		}
	}
	size_t at = all.size() - 1; // the caret's line
	while (at > 0 && all[at].begin > caret) at--;
	const size_t first = at + 1 > lines ? at + 1 - lines : 0;
	return {all.begin() + static_cast<std::ptrdiff_t>(first), all.begin() + static_cast<std::ptrdiff_t>(std::min(first + lines, all.size()))};
}

} // namespace Libs::Graphics::Keyboard

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_KEYBOARDKEYS_H_
