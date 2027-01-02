#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_KEYBOARDKEYS_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_KEYBOARDKEYS_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The on-screen keyboard without its picture: which keys there are, where they lie, where the focus goes and which part of the text is seen.
// gameMenu.cpp draws it (DrawKeyboardCard), systemOverlay.cpp gives it the player's presses.
namespace Libs::Graphics::Keyboard {

enum class Action : unsigned char { Type, Shift, Symbols, Delete, Newline, Cancel, Done };
// The button of a pad that does a key's work wherever the focus is.
enum class Button : unsigned char { None, Square, Triangle, Circle, L2, R2 };
enum class Shift : unsigned char { Off, Once, Lock };

struct Key {
	std::string label;
	Action      action = Action::Type;
	char16_t    types  = 0;    // Type
	float       x = 0, w = 0;  // within the row: 0..1
	bool        on     = false; // Shift that is on
	Button      button = Button::None;
	[[nodiscard]] float Middle() const { return x + w * 0.5f; }
	[[nodiscard]] bool  Word() const { return action != Action::Type || types == u' '; }
};

// What the keys type now: letters, or one of the two pages of signs.
struct Mode {
	Shift    shift = Shift::Off;
	int      page  = 0; // 0 letters, 1 and 2 signs
	uint64_t at_ms = 0; // when Shift was pressed

	// Shift is for one letter; pressed twice in a row it stays. On the signs the same key turns the page.
	void PressShift(uint64_t now_ms) {
		if (page != 0) {
			page = 3 - page;
			return;
		}
		shift = shift == Shift::Off ? Shift::Once : shift == Shift::Once && at_ms != 0 && now_ms - at_ms < 400 ? Shift::Lock : Shift::Off;
		at_ms = now_ms;
	}
	void PressSymbols() { page = page == 0 ? 1 : 0; }
	void Typed(char16_t c) {
		if (shift == Shift::Once && ((c >= u'a' && c <= u'z') || (c >= u'A' && c <= u'Z'))) shift = Shift::Off;
	}
};

struct Wanted {
	bool        number    = false; // digits only
	bool        keys      = true;  // false: a keyboard is connected and the title hides the keys; what ends the entry stays
	Mode        mode      = {};
	bool        latin     = false; // the title takes ASCII alone
	bool        multiline = false;
	const char* done      = "Done";
	float       gap       = 0.01f; // between two keys, as a part of the row
};

using Rows = std::vector<std::vector<Key>>;

inline std::string Utf8(char16_t c) {
	if (c < 0x80) return {static_cast<char>(c)};
	if (c < 0x800) return {static_cast<char>(0xc0 | (c >> 6)), static_cast<char>(0x80 | (c & 0x3f))};
	return {static_cast<char>(0xe0 | (c >> 12)), static_cast<char>(0x80 | ((c >> 6) & 0x3f)), static_cast<char>(0x80 | (c & 0x3f))};
}

inline Rows Keys(const Wanted& want) {
	using namespace std::string_view_literals;
	using Page = std::array<std::u16string_view, 3>;
	static constexpr Page LOWER {u"qwertyuiop"sv, u"asdfghjkl"sv, u"zxcvbnm"sv};
	static constexpr Page UPPER {u"QWERTYUIOP"sv, u"ASDFGHJKL"sv, u"ZXCVBNM"sv};
	// Together with the comma and the full stop beside Space, each title can be given all of ASCII. As many keys in a row as the letters
	// have: the focus stays where it is when the page is turned.
	static constexpr Page SIGNS {u"!@#$%&*()?"sv, u"-_=+/:;'\""sv, u"<>[]\\^~"sv};
	static constexpr Page MORE {u"{}|`\u20ac\u00a3\u00a5\u00a2\u00a7\u00b0"sv, u"\u00bf\u00a1\u00ab\u00bb\u201c\u201d\u2018\u2019\u2026"sv, u"\u2022\u00a9\u00ae\u2122\u00d7\u00f7\u00b1"sv};
	static constexpr Page MORE_LATIN {u"[]{}()<>|\\"sv, u"^~`_=+*%#"sv, u"-/:;'\"&"sv};

	Rows        rows;
	const float columns = want.keys ? (want.number ? 3.0f : 10.0f) : 2.0f;
	const float one     = (1.0f - want.gap * (columns - 1.0f)) / columns;
	float       column  = 0.0f;
	const auto  row     = [&](float from) {
		rows.emplace_back();
		column = from;
	};
	const auto put = [&](Key key, float wide) {
		key.x = column * (one + want.gap);
		key.w = wide * one + (wide - 1.0f) * want.gap;
		column += wide;
		rows.back().push_back(std::move(key));
	};
	const auto types = [&](std::u16string_view line) {
		for (const char16_t c: line) put({Utf8(c), Action::Type, c}, 1.0f);
	};
	const Key cancel {.label = "Cancel", .action = Action::Cancel, .button = Button::Circle}, done {.label = want.done, .action = Action::Done, .button = Button::R2},
	    remove {.label = "Delete", .action = Action::Delete, .button = Button::Square};
	if (!want.keys) {
		row(0.0f);
		put(cancel, 1.0f);
		put(done, 1.0f);
		return rows;
	}
	if (want.number) {
		for (const auto line: {u"123"sv, u"456"sv, u"789"sv, u"-0."sv}) {
			row(0.0f);
			types(line);
		}
		row(0.0f);
		put(cancel, 1.0f);
		put(remove, 1.0f);
		put(done, 1.0f);
		return rows;
	}
	const int   signs = want.mode.page;
	const auto& page  = signs == 1 ? SIGNS : signs == 2 ? (want.latin ? MORE_LATIN : MORE) : want.mode.shift != Shift::Off ? UPPER : LOWER;
	row(0.0f);
	types(u"1234567890"sv);
	row(0.0f);
	types(page[0]);
	row(0.5f);
	types(page[1]);
	row(0.0f);
	put({.label  = signs == 1 ? "1 / 2" : signs == 2 ? "2 / 2" : want.mode.shift == Shift::Lock ? "Caps" : "Shift",
	     .action = Action::Shift,
	     .on     = signs == 0 && want.mode.shift != Shift::Off,
	     .button = Button::L2},
	    1.5f);
	types(page[2]);
	put(remove, 1.5f);
	row(0.0f);
	put(cancel, 1.5f);
	put({.label = signs != 0 ? "ABC" : "#+=", .action = Action::Symbols}, want.multiline ? 1.2f : 1.5f);
	types(u","sv);
	put({.label = "Space", .action = Action::Type, .types = u' ', .button = Button::Triangle}, want.multiline ? 1.8f : 3.0f);
	types(u"."sv);
	if (want.multiline) put({.label = "New line", .action = Action::Newline}, 1.5f);
	put(done, 2.0f);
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

// Where the focus begins: in the middle of the letters or of the digits; without keys on what ends the entry.
inline At Home(const Rows& rows) {
	if (rows.size() == 1) return Find(rows, Action::Done).value_or(At {});
	return rows[1].size() == 3 ? At {1, 1} : At {2, 4};
}

// One step from `at`: along the row, or to the key of the next row that is nearest. Both go round at the end. `at` may come from other rows.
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
		// Two thirds of the room are for what stands before the caret, and what one side does not need is the other's.
		float      used  = 0.0f;
		size_t     begin = caret, end = caret;
		const auto back  = [&](float most) {
			while (begin > 0 && used + width[begin - 1] <= most) used += width[--begin];
		};
		back(room * 2.0f / 3.0f);
		while (end < width.size() && used + width[end] <= room) used += width[end++];
		back(room);
		return {{begin, end}};
	}
	const auto        is_space = [&](size_t i) { return i < space.size() && space[i]; };
	std::vector<Line> all {{0, 0}};
	float             used = 0.0f;
	const auto        next = [&](size_t from) {
		all.back().end = from;
		all.push_back({from, from});
		used = 0.0f;
	};
	for (size_t i = 0; i < width.size(); i++) {
		// A space never begins a line: it stays at the end of a full one, past the edge.
		if (used > 0.0f && used + width[i] > room && !is_space(i)) {
			// The word goes to the next line whole, unless it began this one.
			size_t word = i;
			while (word > all.back().begin && !is_space(word - 1)) word--;
			if (word == all.back().begin) word = i;
			next(word);
			for (size_t k = word; k < i; k++) used += width[k];
			if (used > 0.0f && used + width[i] > room) next(i); // a word longer than a line
		}
		used += width[i];
		all.back().end = i + 1;
		if (width[i] == 0.0f) next(i + 1);
	}
	size_t at = all.size() - 1; // the caret's line
	while (at > 0 && all[at].begin > caret) at--;
	const size_t first = at + 1 > lines ? at + 1 - lines : 0;
	return {all.begin() + static_cast<std::ptrdiff_t>(first), all.begin() + static_cast<std::ptrdiff_t>(std::min(first + lines, all.size()))};
}

} // namespace Libs::Graphics::Keyboard

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_KEYBOARDKEYS_H_
