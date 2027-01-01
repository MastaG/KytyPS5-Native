#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYRULES_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYRULES_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

// What the performance overlay says, judged from when pictures were given to the display. Numbers in, words out: no graphics types, no clock of its own, nothing of a
// title's name. Tested alone (OverlayRulesTests.cpp).
//
// - Nothing is said while nothing is wrong: there is no word for "all well", because even a judder can look like it for a while.
// - A picture is late against the title's own beat, never against 30 or 60 a second.
// - Real and generated pictures are never added up.
// - A cause is named only when it was measured. What limits the rate needs the GPU's clock stamps (Machine::gpu) and is not said without them.
//
// Every time is in milliseconds since the judge began, on a clock that does not jump. For one thread at a time.
namespace Libs::Graphics::OverlayRules {

enum class PictureKind : uint8_t { Real, Generated };

// How much is shown: the rate, one line of what runs, one bar with the machine too, a panel, and a panel with the developer's figures.
enum class Level : uint8_t { Off, Fps, Line, Bar, Panel, Full };
[[nodiscard]] const char* LevelKey(Level level); // in files: "off", "fps", "line", ...
[[nodiscard]] int         LevelOfKey(const char* key); // -1: null, or none of them
// How large it is drawn, in percent. 100 is three quarters of the design's size on a screen, and all of it in a headset, where a picture has fewer pixels for a degree.
inline constexpr std::array SCALES {75, 100, 125, 150, 175, 200};
[[nodiscard]] constexpr float SizeOf(int percent, bool headset) { return static_cast<float>(percent) / 100 * (headset ? 1.0f : 0.75f); }
[[nodiscard]] int ScaleOfKey(const char* key); // "125"; null, or none of them: 100
// Where on the display it is: Steam's six, in its order. Then those that only a headset has: below a controller, and on a forearm, where it is seen while the player looks there.
enum class Position : uint8_t { TopLeft, TopCenter, TopRight, BottomRight, BottomCenter, BottomLeft, LeftHand, RightHand, LeftSleeve, RightSleeve };
inline constexpr int           POSITIONS = 6, VR_POSITIONS = 10;
[[nodiscard]] constexpr bool   OnArm(Position p) { return p >= Position::LeftHand; }
[[nodiscard]] constexpr bool   AtBottom(Position p) { return p >= Position::BottomRight && !OnArm(p); }
[[nodiscard]] constexpr bool   AtRight(Position p) { return p == Position::TopRight || p == Position::BottomRight; }
[[nodiscard]] constexpr bool   AtCenter(Position p) { return p == Position::TopCenter || p == Position::BottomCenter; }
[[nodiscard]] const char* PositionKey(Position position); // "top_left", ...
[[nodiscard]] Position    PositionOfKey(const char* key); // null, or none of the display's: TopLeft
[[nodiscard]] std::optional<Position> VrPositionOfKey(const char* key); // null, or none of them: nothing

// Of the machine and of what runs on it, once a second or so.
struct Machine {
	double refresh_hz    = 0; // of the display; 0: not known
	double frame_limit   = 0; // Steam's, frames a second; 0: none
	bool   vrr           = true;
	double busiest_thread = 0; // per cent of a core
	double stall_percent = 0; // of the last 10 s, in which every task waited for memory (PSI "full")
	bool   memory_rule   = false; // Kyty's own rule takes memory for short (picture/memory/pressure.h)
	bool   memory_told   = false; // a stage is off or waits for memory, and its state beside the word says so
	// From the GPU's clock stamps, in milliseconds a frame. Nothing: there are none, and no limit is named.
	struct Gpu {
		double                frame    = 0;
		double                graphics = 0; // at work, without its waits
		std::optional<double> compute;
		std::optional<double> either; // graphics or compute at work: not their sum, they overlap
		std::optional<double> waits;  // graphics stood for a signal
	};
	std::optional<Gpu>  gpu;
	std::optional<bool> timer; // the title waits for a timer or a vblank; nothing: nobody looks
	// KytyLink's app, while one is connected.
	struct Link {
		uint32_t dropped  = 0; // pictures in the last second
		double   total_ms = 0; // 0: the app does not tell
		bool     headset  = false;
	};
	std::optional<Link> link;
};

enum class Word : uint8_t {
	None,
	Stands,      // no picture for `ms` until now
	Stops,       // `count` of them, the longest `ms`
	Froze,       // once, `ms`
	Slow,        // rows of late pictures, `ms` in all
	Hitches,     // `count`
	Hitch,       // one, `ms`
	Uneven,      // the title itself
	FgUneven,    // the title is even, what is shown is not
	MemoryShort,
};

struct Trouble {
	Word     word  = Word::None;
	uint32_t count = 0;
	double   ms    = 0;

	explicit operator bool() const { return word != Word::None; }
};
[[nodiscard]] std::string TroubleText(const Trouble& trouble, bool how_long = true); // "6 stops 4.4 s", "3 hitches", "FG uneven"; none: empty

enum class RateLimit : uint8_t { None, Gpu, Cpu };
[[nodiscard]] const char* LimitText(RateLimit limit);

// An upscaler or a frame generation beside what was asked for.
enum class State : uint8_t { AsAsked, Starts, Paused, Off, NotNeeded, Instead };
struct Feature {
	std::string name {};    // as the player reads it: "FSR 4", "DLSS", "2x"; empty: nothing was asked for (the game's own upscaler, no frame generation)
	State       state = State::AsAsked;
	std::string reason {};  // one to three words, for the player; may be empty
	std::string instead {}; // State::Instead: what runs
	bool        needs_memory = false; // the reason is that memory is short
};
struct Running {
	Feature upscaler, frame_generation;
};

// One picture as it was given to the display.
struct ShownPicture {
	double      at   = 0;
	float       ms   = 0; // since the one before
	PictureKind kind = PictureKind::Real;
	bool        late = false;
};

// The last ones, oldest first: ten seconds at 400 a second, less at more. 64 KB, taken at once.
class Pictures {
public:
	static constexpr size_t MOST = 4096;

	Pictures() { m_all.reserve(MOST); }
	void Add(const ShownPicture& picture) {
		if (m_all.size() < MOST) {
			m_all.push_back(picture);
		} else {
			m_all[m_added % MOST] = picture;
		}
		m_added++;
	}
	[[nodiscard]] uint64_t Begin() const { return m_added - m_all.size(); } // numbers of pictures; they stay theirs
	[[nodiscard]] uint64_t End() const { return m_added; }
	[[nodiscard]] const ShownPicture& operator[](uint64_t number) const { return m_all[number % MOST]; }
	void                              SetLate(uint64_t number, bool late) { m_all[number % MOST].late = late; }
	// The first one after `at`, looked for from the newest.
	[[nodiscard]] uint64_t After(double at) const {
		uint64_t i = End();
		while (i > Begin() && (*this)[i - 1].at > at) {
			i--;
		}
		return i;
	}

private:
	std::vector<ShownPicture> m_all;
	uint64_t                  m_added = 0;
};

// For levels 3 and 4: what was told.
struct Told {
	Trouble trouble;
	double  at    = 0;
	bool    fresh = false; // it still counts for the word
};

class Judge {
public:
	static constexpr double TICK_MS = 250; // between two calls of Tick. What has to last for a while has to be seen at least every fourth of them

	Judge();
	// Frame generation makes pictures between the title's. When that changes, the usual time between two pictures is learned anew.
	void Generates(bool on);
	// The title is held, by the menu for example: that it stands is no trouble, and the time until its next picture is nobody's. All that was known of it stays as it was.
	void Paused(bool on);
	[[nodiscard]] bool IsPaused() const { return m_paused; }
	// A picture was given to the display, `ms` after the one before.
	void Shown(double at, double ms, PictureKind kind);
	// The title gave a frame, `ms` after the one before. Only told apart while pictures are generated: else a picture shown is one, and this does nothing.
	void Frame(double at, double ms);
	void Tick(double now, const Machine& machine);

	// Real pictures a second, over the last two seconds of them. Stops of half a second and more are named, not averaged in, unless every picture takes that long.
	// Nothing: there is none, or it stands.
	[[nodiscard]] std::optional<int> Rate() const { return m_stands > 0 ? std::nullopt : m_rate; }
	[[nodiscard]] int                Generated() const { return m_stands > 0 ? 0 : m_generated; } // beside them
	[[nodiscard]] double             MeasuredRate() const { return m_measured; }                    // before it is held still; 0: none
	[[nodiscard]] const Trouble&     Now() const { return m_trouble; }
	// From the line on; "CPU limit" in the panels only, for as long as nobody sees whether the title waits for a timer.
	[[nodiscard]] RateLimit Limit(Level level) const { return level < (m_limit.now == RateLimit::Cpu && !m_sees_timer ? Level::Panel : Level::Line) ? RateLimit::None : m_limit.now; }
	[[nodiscard]] bool  Fair() const { return m_fair; } // means over the last seconds tell something: not across stops
	[[nodiscard]] double LongestUsual() const { return m_longer; } // of the ordinary ones: a title that goes 25, 42, 25 has two
	[[nodiscard]] double Seen() const { return m_now; } // the last Tick
	[[nodiscard]] double Beat() const { return m_beat; } // the title's usual time between two pictures; 0: not known yet

	// While an app is connected, always: how old its pictures are says something also when all is well.
	struct LinkWord {
		std::string delay; // "61 ms"; "on" when the app does not tell
		std::string lost;  // "8 lost/s"; empty: none
		bool        warns = false; // pictures are lost, with a sign of its own: in a headset, where KytyLink shows none, and only beside no other
	};
	[[nodiscard]] const std::optional<LinkWord>& LinkSays() const { return m_link; }

	[[nodiscard]] std::vector<Told> List() const; // the last three, the newest first
	struct Gaps {
		double real = 0, generated = 0;
	};
	[[nodiscard]] Gaps UnevenGaps() const; // the middle time before a real and before a generated picture, while it is uneven

	[[nodiscard]] const Pictures& All() const { return m_shown; }
	[[nodiscard]] const Pictures& Frames() const { return m_frames; }
	[[nodiscard]] size_t          Events() const { return m_events.size() + (m_open ? 1 : 0); } // kept for the list

private:
	// A row of late pictures, with at most one ordinary between two of them.
	struct Event {
		double   from = 0, to = 0;
		uint64_t first = 0; // number of its first picture
		uint32_t late = 0, all = 0, ordinary = 0;
		double   worst = 0, lost = 0, usual = 0;
		uint32_t stops = 0;
		double   even  = 1; // share of its pictures near its middle one
		bool     told  = false;
	};
	template <typename T>
	struct Held {
		T      now {};
		T      wanted {};
		double since = 0, looked = 0;
		bool   waiting = false;

		// `want` becomes `now` when it was wanted for `on`, or `off` when it is nothing.
		void Step(T want, double at, double on, double off) {
			waiting = waiting && at - looked <= 4 * TICK_MS; // (nobody knows what was between)
			looked  = at;
			if (want == now) {
				waiting = false;
				return;
			}
			if (!waiting || wanted != want) {
				wanted  = want;
				since   = at;
				waiting = true;
			}
			if (at - since >= (want != T {} ? on : off)) {
				now     = want;
				waiting = false;
			}
		}
	};
	enum class Keeper : uint8_t { Nothing, Timer, FixedRefresh, Limit, RefreshStep, Clocked, TooLittle };

	[[nodiscard]] static bool IsRow(const Event& e);
	[[nodiscard]] static bool Counts(const Event& e);
	[[nodiscard]] static Trouble Describe(const std::vector<Event>& events, bool alone);
	[[nodiscard]] bool   Late(double ms) const;
	[[nodiscard]] double UnevenShare(const Pictures& pictures, bool generates) const;
	[[nodiscard]] Keeper KeepsRate(const Machine& machine) const;
	void                 CountRate();
	void                 LateOne(uint64_t number, double ms);
	void                 Close(); // the row of late ones
	void                 JudgeTrouble(const Machine& machine);
	void                 JudgeLimit(const Machine& machine);
	void                 JudgeLink(const Machine& machine);

	bool                m_generates = false, m_paused = false;
	bool                m_learns = true, m_skips_shown = false, m_skips_frame = false;
	double              m_now       = 0;
	Pictures            m_shown, m_frames;
	std::vector<double> m_usual; // the last ordinary times between two pictures
	std::vector<double> m_late, m_moving, m_sorted; // for LateOne and Shown, which run for every picture: kept, so that they ask for no memory
	double              m_beat = 0, m_longer = 0;
	std::vector<Event>  m_events; // over, oldest first
	std::optional<Event> m_open;
	double              m_stands = 0, m_last_at = -1; // the last picture, also one that is left out; -1: none

	std::optional<int>    m_rate;
	double                m_rate_at = -1e9, m_measured = 0;
	std::optional<double> m_off_by_one;
	int                   m_generated = 0;

	Held<bool>  m_uneven;
	double      m_uneven_from = 0;
	Trouble     m_trouble;
	Held<RateLimit> m_limit;
	bool        m_fair       = false;
	bool        m_sees_timer = false;
	std::optional<LinkWord> m_link;
};

// The colour of a value: none, unless the machine itself is at a limit. Never a threshold of Kyty's own, so nothing that stays as it is gets one.
enum class Warn : uint8_t { None, Near, Hot };

// The GPU's heat, by the limits of the governor that sets its clock: above the first it takes clock away, and gives it back only below the second.
// Hot: it has, while the GPU has work. Near: two degrees or less to go. No governor, no limit, no colour.
class Heat {
public:
	struct Limits {
		double throttles = 0, recovers = 0; // degrees
		double most_mhz  = 0;               // the clock it allows a cool one
	};
	Warn Step(const std::optional<Limits>& limits, std::optional<double> celsius, std::optional<double> mhz, std::optional<double> busy_percent);

private:
	bool m_over = false, m_near = false;
};

// Red: every task waits for memory for a tenth of the time. Amber: Kyty's own rule, or a stage that is off for it. How many megabytes are free says neither.
[[nodiscard]] Warn MemoryWarn(const Machine& machine);

// What runs, from the line on. As soon as one thing differs from what was asked, what runs as asked is left out.
struct Part {
	std::string text;
	bool        differs = false;
	bool        upscaler = false;
};
[[nodiscard]] std::vector<Part> TailParts(const Running& running);

} // namespace Libs::Graphics::OverlayRules

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_OVERLAYRULES_H_
