#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYLAYOUT_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYLAYOUT_H_

#include "graphics/presentation/linkFigures.h"
#include "graphics/presentation/overlayRules.h"

#include <cmath>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What of the performance overlay stands where, from what is judged (overlayRules.h) and what is measured. No graphics types; performanceOverlay.cpp paints it.
// All lengths are for a display of 1920 x 1080. What nobody measured is left out: no "n/a", no 0 in its place.
namespace Libs::Graphics::OverlayRules {

// Labels have a hue that says which figure it is, never whether it is good. Values are Text, or Near and Hot while the machine itself is at a limit (Warn).
enum class Tint : uint8_t { Text, Dim, Fps, Upscaler, Gpu, Cpu, Free, Link, Real, Generated, Near, Hot };

// Which second of the day the judge's zero was, for the times in its list. It stays as it was first seen: made anew at each look, a time would hop by a second with
// the rounding. Only a clock that was set, or a machine that slept, moves it. The day itself does not count: at midnight nothing changes.
class DayClock {
public:
	[[nodiscard]] double Began(double second_of_day, double judge_ms) {
		const double began = second_of_day - judge_ms / 1000;
		if (!m_began || std::abs(std::remainder(began - *m_began, 86400.0)) > SET_FROM) {
			m_began = began;
		}
		return *m_began;
	}

private:
	static constexpr double SET_FROM = 2; // seconds
	std::optional<double>   m_began;
};

// What is measured, once a second or so.
struct Figures {
	Running running;
	// How the picture is made.
	struct Picture {
		int         render_h = 0;     // 0: the game's size, which is not known
		bool        up_to    = false; // it changes with the load, up to that
		std::string upscaler;         // that runs; empty: the game's own
		int         output_h = 0;
		bool        stretched = false; // the game's own TAA leaves the size as it is, and its last pass stretches the picture
		int         now_h     = 0;     // where it changes: the last picture's height; 0: not seen
	};
	std::optional<Picture> picture;
	std::string            game_upscaler; // the title's own: "TAA (game)"; shown while none of Kyty's is chosen
	double                 upscaler_ms = 0; // a frame, on the GPU, its own work alone; 0: not known, or none of Kyty's runs

	std::string            generator; // of the generated pictures: "MAKO"; before the name in `running`

	std::optional<double> gpu_ms, frame_ms; // of one frame: the GPU busy with it, its waits included, and all of it
	std::optional<double> gpu_celsius, gpu_mhz, cpu_percent, cpu_celsius, busiest_thread;
	std::vector<float>    cores; // each of the CPU's threads, 0 to 1
	struct Thread {
		std::string name; // empty: it has none
		double      percent = 0; // of a core
	};
	std::vector<Thread>   threads; // the busiest first
	Warn                  heat = Warn::None; // the GPU's
	std::optional<uint64_t> free_bytes, own_bytes; // own: Kyty's process, without what only the GPU has
	double                gpu_gb = -1, gpu_gb_most = -1; // what the GPU can reach of the memory, every program's, and how much it may be; -1: not known
	double                stall_percent = 0;
	std::optional<double> read_mb, read_mb_most; // megabytes a second Kyty had a drive read, whichever the title is on (nothing that was in memory already): now, and the most of ten seconds
	Warn                  memory = Warn::None;

	std::optional<Libs::Link::Figures> link;
	Libs::Link::Limit                  link_limit = Libs::Link::Limit::None;

	double refresh_hz = 0, frame_limit = 0; // 0: not known, none
	bool   vrr = false, hdr = false;

	std::string clock;              // "21:14"
	std::optional<double> began;    // the second of the day at the judge's zero (DayClock)
	std::string title, build;       // "PPSA01234 v01.000"
};

struct Piece {
	enum class Kind : uint8_t { Text, Sign, Rule, Graph };
	Kind        kind = Kind::Text;
	std::string text;
	Tint        tint   = Tint::Text;
	float       before = 0;
	std::string place  = {}; // as Row::Value::place
};
struct Group {
	std::vector<Piece> pieces;
	int                goes = 0; // 1 is the first to go when it gets too wide; 0: stays
	int                line = 0; // of a docked head
};

struct Row {
	enum class Kind : uint8_t { Fact, Trouble, Graph, Gap };
	struct Value {
		std::string text;
		Tint        tint = Tint::Text;
		std::string place = {}; // of one that changes all the time: it gets the room of this, so what follows stays where it is, and the panel as wide
	};
	Kind                     kind = Kind::Fact;
	std::string              label; // Trouble: its words
	Tint                     hue = Tint::Dim;
	std::vector<Value>       values;
	std::string              widest;        // of a value that changes all the time: the panel is wide enough for this one
	std::string              brief, brief_widest; // in its place, before a row goes because the panel gets too large
	std::optional<double>    bar;           // 0 to 1, behind the value
	std::vector<float>       columns;       // 0 to 1 each, in place of values
	std::optional<PictureKind> mark;        // before the label, as in the graph
	std::string              at;            // Trouble: when
	bool                     fresh = false; // Trouble: it counts for the word
	bool                     legend = false, apart = false; // Graph; apart: a line each for real and generated pictures
	float                    goes = 0;      // the largest goes first when it gets too large; 0: stays
	bool                     second = false; // in the second column (Place::docked)
};

// The width of a text in a size (its em).
using Measure = std::function<float(std::string_view text, float size)>;

// Where it is drawn, and how large (1: the design's size). `width`, `height`: the display's, in the design's lengths at size 1; docked: its own, whatever it says.
struct Place {
	float    size = 1;
	Position at   = Position::TopLeft;
	float    width = 1920, height = 1080;
	bool     marks = false; // FKAT's are on the picture (fkat.h)
	bool     apart  = false; // the headset's app has one of its own: this one is the display's alone, and keeps no distance for the headset's view
	bool     docked = false; // not on the display: a headset's app hangs it at a hand, a sleeve or an edge of the view. Compact, in the upper left corner, and always as large as its level is
};

// For Place::docked. Each level has one size, however long its texts are: what hangs at a hand must not grow and shrink. The bar is the display's, in three lines.
struct DockSize {
	float width = 0, height = 0; // in the design's lengths
};
[[nodiscard]] constexpr DockSize DockSizeOf(Level level) {
	switch (level) {
		case Level::Off: break;
		case Level::Fps: return {400, 34};
		case Level::Line: return {480, 66};
		case Level::Bar: return {720, 98};
		case Level::Panel: return {800, 340};
		case Level::Full: return {800, 510};
	}
	return {};
}
inline constexpr float DOCK_SCALE = 1.25f; // of the design's size, in a display's pixels at 1080 lines: read from an arm's length
inline constexpr float DOCK_MM    = 0.30f; // one of the design's lengths at 100 %: the panel is 24 cm wide
inline constexpr float VIEW_MM    = 1.0f;  // the same at an edge of the view, seen from 1.5 m: 30 degrees
[[nodiscard]] inline Place DockedPlace(Level level) {
	return {.size = DOCK_SCALE, .width = DockSizeOf(level).width, .height = DockSizeOf(level).height, .docked = true};
}

struct Arranged {
	static constexpr float HEAD_SIZE = 26, ROW_SIZE = 20, HEAD_HEIGHT = 34, PAD = 14, GROUP_GAP = 20;
	static constexpr float SIGN = HEAD_SIZE * 0.7f, RULE = 14, GRAPH_WIDTH = 150, GRAPH_HEIGHT = 23; // in the head
	static constexpr float SHADOW = 6, SHADOW_DOWN = 2; // around it, and so much further down
	static constexpr float DOCKED_AT = SHADOW + 2; // from the corner of its place: a smoothed edge reaches a little farther
	static constexpr float LINE_HEIGHT = 32; // from one line of a docked head to the next
	static constexpr float COLUMN = 12, COLUMN_GAP = 3, COLUMN_HEIGHT = 18; // one of a row's columns, the gap to the next within it
	static constexpr float VALUE_GAP = 13; // between two values of a row
	static constexpr float BETWEEN = 30; // the two columns
	static constexpr float EDGE = 3; // more above or below the text where that is the display's edge: right at the bezel it is hard to read (at the sides PAD is enough). The block itself stays at the edge

	std::vector<Group> head;
	std::vector<Row>   rows;
	std::string        corner; // the time, at the right end of a panel's head, or of a docked bar's
	bool               still = false;
	float              x = 0, y = 0, width = 0, height = 0;
	bool               left = true, top = true, right = false, bottom = false; // the edges of the display that it touches
	float              round  = 6;  // of the corners that touch no edge
	float              pitch  = 33; // from one row to the next
	float              values = 0;  // from the left of the text to the rows' values
	float              second = 0, second_values = 0; // the same to the second column, and from there to its values; 0: there is none

	// Where the text begins and ends, and what is above the first line.
	[[nodiscard]] float TextLeft() const { return x + PAD; }
	[[nodiscard]] float TextRight() const { return x + width - PAD; }
	[[nodiscard]] float RowsRight() const { return second > 0 ? TextLeft() + second - BETWEEN : TextRight(); } // of the first column
	[[nodiscard]] float TextTop() const { return y + (top ? EDGE : 0); }
	[[nodiscard]] float HeightOf(const Row& row) const;
	[[nodiscard]] float Area() const; // with its shadow, as far as that is on the display
};
// So many of a display's 1080 lines a docked one takes, with its shadow.
[[nodiscard]] constexpr float DockRoom(Level level) { return (DockSizeOf(level).height + 2 * Arranged::DOCKED_AT + Arranged::SHADOW_DOWN) * DOCK_SCALE; }
[[nodiscard]] float WidthOf(const Piece& piece, const Measure& measure); // with what is before it
[[nodiscard]] float WidthOf(const std::vector<Group>& head, const Measure& measure);

// The head: the rate, a trouble or a limit, what runs, the link; in the bar the machine too. Without `measure` nothing is left out for its width.
// `size`: how large it is drawn (1: the design's size). All lengths are of the design, so the display is smaller for a larger one.
[[nodiscard]] std::vector<Group> Head(const Judge& judge, const Figures& figures, Level level, const Measure& measure, float size = 1);
// As a text: "33 fps +33 ▲ FG uneven  DLSS · FG 2x".
[[nodiscard]] std::string TextOf(const std::vector<Group>& head);
[[nodiscard]] std::string LineText(const Judge& judge, const Running& running, Level level);

[[nodiscard]] Arranged Arrange(const Judge& judge, const Figures& figures, Level level, const Measure& measure, const Place& place = {});
// What of the display it may take, one part of so many: an image of its own is made up to there (SystemOverlay::PanelOf).
[[nodiscard]] constexpr int LargestPart(float size) { return size > 1 ? 4 : 8; }

// The last ten seconds, a mark for each picture: across when, up how long it stood. In a box of `width` and `height` from its upper left corner.
struct GraphMark {
	float x = 0, y = 0, width = 0, height = 0;
	Tint  tint  = Tint::Real;
	float alpha = 1;
};
struct Graph {
	std::vector<GraphMark> marks;
	std::vector<double>    lines_ms; // the usual time between two pictures; apart: before a real one, before a generated one
	std::vector<float>     lines_y;
};
[[nodiscard]] Graph MakeGraph(const Judge& judge, float width, float height, bool apart);

// Against burning in. The rate dims when nothing has changed for half a minute, and the text goes round a little inside its strip, a step in three minutes.
class Rest {
public:
	[[nodiscard]] bool Still(const std::string& line, double now); // milliseconds
	struct Off {
		float x = 0, y = 0;
	};
	[[nodiscard]] static Off Wander(double now);

private:
	std::string m_line;
	double      m_since = 0;
};

} // namespace Libs::Graphics::OverlayRules

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYLAYOUT_H_
