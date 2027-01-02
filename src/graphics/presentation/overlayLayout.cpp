#include "graphics/presentation/overlayLayout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <iterator>
#include <span>
#include <utility>

namespace Libs::Graphics::OverlayRules {

namespace {

constexpr float  DISPLAY_WIDTH = 1920, DISPLAY_HEIGHT = 1080;
constexpr float  LINE_MOST = 672;                           // a third of the display: it stays left of what titles have in the middle
constexpr float  BAR_MOST = 1640, BAR_MOST_HEADSET = 1440;  // KytyLink's sign begins at 1666. In a headset both sides stay free
constexpr float  HEADSET_X = 240, HEADSET_Y = 200;          // for an app that hangs the whole display before the player: its edges are far out there
constexpr float  HEADSET_ROUND = 7;                         // it hangs free there, and a screen's corners are a fifth of a degree: nobody would see them
constexpr float  UNDER_STRIP = 60, BESIDE_BAR = 40;          // FKAT's strip is at the middle of the upper edge, its bar at the left one. They lie over the overlay
// The places of a load and of a thread's name (Row::Value::place). A name has 15 characters at most, and hardly one is as wide as so many n.
constexpr const char* A_LOAD = "100 %";
constexpr const char* A_HEAT = "100 °C";
constexpr const char* A_NAME = "nnnnnnnnnnnnnnn";
constexpr float  PANEL_LEAST = 372, LABEL_LEAST = 84;
constexpr double SHOWN_FOR = 10000;                            // the graph
constexpr double STILL_AFTER = 30000, WANDERS = 180000;

[[gnu::format(printf, 1, 2)]] std::string Text(const char* format, ...) {
	char    buffer[96];
	va_list args;
	va_start(args, format);
	std::vsnprintf(buffer, sizeof(buffer), format, args);
	va_end(args);
	return buffer;
}

int Rounded(double v) {
	return static_cast<int>(std::floor(v + 0.5));
}

Tint TintOf(Warn warn) {
	return warn == Warn::Hot ? Tint::Hot : warn == Warn::Near ? Tint::Near : Tint::Text;
}

std::string Degrees(const std::optional<double>& celsius) {
	return celsius ? Text("%d °C", Rounded(*celsius)) : std::string();
}

std::string Percent(const std::optional<double>& percent) {
	return percent ? Text("%d %%", Rounded(*percent)) : std::string();
}

std::string Free(const Figures& f) {
	if (!f.free_bytes) {
		return {};
	}
	const double mib = static_cast<double>(*f.free_bytes) / (1024.0 * 1024.0);
	return mib >= 1000 ? Text("%.1f GB", mib / 1024) : Text("%d MB", Rounded(mib));
}

std::string Lines(int height) {
	return height == 2160 ? "4K" : Text("%dp", height);
}

std::string Mbit(const Libs::Link::Figures& link) {
	return link.kbit != 0 ? Text("%.0f Mbit/s", link.kbit / 1000.0) : std::string();
}

Tint StreamTint(const Libs::Link::Figures& link) {
	return link.quality != 0 && link.quality < Libs::Link::LimitRule::FULL ? Tint::Near : Tint::Text;
}

// How much of a frame the GPU is busy with it. Nothing: not measured, or no mean is fair.
std::optional<double> GpuShare(const Judge& judge, const Figures& f) {
	if (!f.gpu_ms || !f.frame_ms || *f.frame_ms <= 0 || !judge.Fair()) {
		return std::nullopt;
	}
	return std::clamp(*f.gpu_ms / *f.frame_ms, 0.0, 1.0);
}

Piece Words(std::string text, Tint tint, float before = 0) {
	return {.kind = Piece::Kind::Text, .text = std::move(text), .tint = tint, .before = before};
}

Piece Mark(Piece::Kind kind) {
	return {.kind = kind, .text = {}};
}

// A label and what is measured of it; nothing without a value.
void AddFigure(std::vector<Group>& head, const char* label, Tint hue, std::vector<Row::Value> values, int goes = 0) {
	std::erase_if(values, [](const Row::Value& v) { return v.text.empty(); });
	if (values.empty()) {
		return;
	}
	Group group;
	group.goes = goes;
	group.pieces.push_back(Mark(Piece::Kind::Rule));
	group.pieces.push_back(Words(label, hue));
	float before = 8;
	for (auto& value: values) {
		group.pieces.push_back(Words(std::move(value.text), value.tint, before));
		group.pieces.back().place = std::move(value.place);
		before = 13;
	}
	head.push_back(std::move(group));
}

void AddLink(std::vector<Group>& head, const Judge& judge, const Figures& figures, Level level) {
	const auto& says = judge.LinkSays();
	if (!says || (level != Level::Line && level != Level::Bar && !says->warns)) {
		return;
	}
	Group group;
	if (level == Level::Bar) {
		group.pieces.push_back(Mark(Piece::Kind::Rule));
	}
	if (says->warns) {
		group.pieces.push_back(Mark(Piece::Kind::Sign));
	}
	group.pieces.push_back(Words("Link", Tint::Link, says->warns ? 8 : 0));
	group.pieces.push_back(Words(says->delay, Tint::Text, 8));
	if (level == Level::Bar && figures.link && figures.link->kbit != 0) {
		group.pieces.push_back(Words(Mbit(*figures.link), StreamTint(*figures.link), 13));
	}
	if (!says->lost.empty()) {
		group.pieces.push_back(Words(says->lost, Tint::Hot, 13));
	}
	head.push_back(std::move(group));
}

Group One(Piece piece, int goes = 0) {
	Group group;
	group.pieces.push_back(std::move(piece));
	group.goes = goes;
	return group;
}

Group TailGroup(const std::vector<Part>& parts) {
	Group group;
	for (const auto& part: parts) {
		const bool first = group.pieces.empty();
		if (!first) {
			group.pieces.push_back(Words("·", Tint::Dim, 7));
		}
		group.pieces.push_back(Words(part.text, part.differs ? Tint::Text : Tint::Upscaler, first ? 0 : 7));
	}
	return group;
}

Group TroubleGroup(std::string words) {
	Group group = One(Mark(Piece::Kind::Sign));
	group.pieces.push_back(Words(std::move(words), Tint::Text, 8));
	return group;
}

// "2x paused: memory", "FSR 4 Lite, not Full"
std::string StateText(const Feature& feature) {
	const std::string why = feature.reason.empty() ? "" : ": " + feature.reason;
	switch (feature.state) {
		case State::AsAsked: break;
		case State::Starts: return feature.name + " starts";
		case State::Paused: return feature.name + " paused" + why;
		case State::Off: return feature.name + " off" + why;
		case State::NotNeeded: return feature.name + " not needed" + why;
		case State::Instead: return (feature.instead.starts_with("FG ") ? feature.instead.substr(3) : feature.instead) + ", not " + feature.name;
	}
	return feature.name;
}

// The rows, with a gap between two groups of them.
class Rows {
public:
	void Next() { m_gap = !m_rows.empty(); }
	Row& Add(Row::Kind kind, std::string label = {}, Tint hue = Tint::Dim) {
		if (std::exchange(m_gap, false)) {
			m_rows.emplace_back().kind = Row::Kind::Gap;
		}
		auto& row = m_rows.emplace_back();
		row.kind  = kind;
		row.label = std::move(label);
		row.hue   = hue;
		return row;
	}
	// Nothing when no value is known.
	Row* Fact(const char* label, Tint hue, std::vector<Row::Value> values, float goes = 0) {
		std::erase_if(values, [](const Row::Value& v) { return v.text.empty(); });
		if (values.empty()) {
			return nullptr;
		}
		auto& row  = Add(Row::Kind::Fact, label, hue);
		row.values = std::move(values);
		row.goes   = goes;
		return &row;
	}
	Row* Fact(const char* label, Tint hue, std::string value, float goes = 0) {
		std::vector<Row::Value> values;
		values.push_back({std::move(value), Tint::Text});
		return Fact(label, hue, std::move(values), goes);
	}
	[[nodiscard]] size_t           Count() const { return m_rows.size(); }
	[[nodiscard]] std::vector<Row> Take() { return std::move(m_rows); }

private:
	std::vector<Row> m_rows;
	bool             m_gap = false;
};

void MachineRows(Rows& rows, const Judge& judge, const Figures& f, Level level) {
	if (f.gpu_ms && f.frame_ms && *f.frame_ms > 0) {
		const auto share = GpuShare(judge, f);
		rows.Fact("GPU busy", Tint::Gpu, share ? Text("%.1f of %.1f ms", *f.gpu_ms, *f.frame_ms) : "–")->bar = share;
	}
	const bool hot = f.heat == Warn::Hot;
	rows.Fact("GPU", Tint::Gpu, {{Degrees(f.gpu_celsius), TintOf(f.heat)}, {f.gpu_mhz && (hot || level == Level::Full) ? Text("%.0f MHz", *f.gpu_mhz) : "", hot ? Tint::Hot : Tint::Text}});
	rows.Fact("CPU", Tint::Cpu, {{Percent(f.cpu_percent), Tint::Text, A_LOAD}, {Degrees(f.cpu_celsius), Tint::Text}});
	if (level == Level::Full) {
		if (!f.cores.empty()) {
			auto& row   = rows.Add(Row::Kind::Fact, "Cores", Tint::Cpu);
			row.columns = f.cores;
			row.goes    = 1.7f;
		}
		const auto threads = std::span(f.threads).first(std::min<size_t>(f.threads.size(), 3));
		if (std::ranges::all_of(threads, [](const auto& t) { return t.name.empty(); })) { // (a title that names none: their loads alone)
			std::vector<Row::Value> loads;
			for (const auto& thread: threads) {
				loads.push_back({Percent(thread.percent), Tint::Text, A_LOAD});
			}
			rows.Fact("Threads", Tint::Cpu, std::move(loads), 1.2f);
		} else {
			for (size_t i = 0; i < threads.size(); i++) {
				rows.Fact(i == 0 ? "Threads" : "", Tint::Cpu, {{Percent(threads[i].percent), Tint::Text, A_LOAD}, {threads[i].name.empty() ? "no name" : threads[i].name, Tint::Dim, A_NAME}}, i == 0 ? 1.2f : 2.1f);
			}
		}
		rows.Next();
	}
	rows.Fact("Free", Tint::Free, {{Free(f), TintOf(f.memory)}});
	if (level == Level::Full) {
		rows.Fact("Kyty", Tint::Free, f.own_bytes ? Text("%.1f GB", static_cast<double>(*f.own_bytes) / (1ull << 30u)) : "", 1.9f);
		rows.Fact("GPU memory", Tint::Free, f.gpu_gb >= 0 && f.gpu_gb_most > 0 ? Text("%.1f of %.1f GB", f.gpu_gb, f.gpu_gb_most) : "", 1.65f);
	}
	rows.Fact("Storage", Tint::Dim, {{f.read_mb ? Text("%.0f MB/s", *f.read_mb) : "", Tint::Text}, {f.read_mb_most && *f.read_mb_most >= 1 ? Text("peak %.0f", *f.read_mb_most) : "", Tint::Dim}}, 1.1f);
	rows.Fact("Stall", Tint::Free, {{f.stall_percent >= 1 ? Percent(f.stall_percent) : "", f.memory == Warn::Hot ? Tint::Hot : Tint::Text}}, 5.5f);
}

void PictureRows(Rows& rows, const Figures& f) {
	const auto& upscaler = f.running.upscaler;
	if (f.picture) {
		const auto& p    = *f.picture;
		const auto  size = [&p](int now) { return Lines(now) + " (up to " + Lines(p.render_h) + ")"; };
		std::string text = p.render_h == 0 ? "" : p.now_h == 0 ? (p.up_to ? "up to " : "") + Lines(p.render_h) : p.now_h == p.render_h ? Lines(p.now_h) : size(p.now_h);
		const auto  head = text.size();
		const bool  same = p.stretched && p.render_h >= p.output_h; // (nothing to stretch)
		for (const auto& part: {p.stretched && !same ? "stretched" : p.upscaler, !same && p.output_h != 0 ? Lines(p.output_h) : std::string()}) {
			if (!part.empty()) {
				text += (text.empty() ? "" : " → ") + part;
			}
		}
		auto* const row = rows.Fact("Picture", Tint::Upscaler, text);
		if (row != nullptr && p.now_h != 0) { // (or the panel's width goes with the load)
			row->widest       = size(1440) + text.substr(head);
			row->brief        = Lines(p.now_h) + text.substr(head);
			row->brief_widest = Lines(1440) + text.substr(head);
		}
	}
	const bool        runs = upscaler.state == State::AsAsked || upscaler.state == State::Instead;
	const std::string took = runs && f.upscaler_ms > 0 ? Text("%.1f ms", f.upscaler_ms) : std::string();
	if (upscaler.state != State::AsAsked) {
		rows.Fact("Upscaler", Tint::Upscaler, {{StateText(upscaler), Tint::Text}, {took, Tint::Text}});
	} else if (f.picture && f.picture->upscaler.empty()) {
		rows.Fact("Upscaler", Tint::Upscaler, f.game_upscaler);
	} else if (!took.empty()) { // (its name stands in the row above, too: this one goes when there is no room)
		rows.Fact("Upscaler", Tint::Upscaler, {{f.picture ? f.picture->upscaler : upscaler.name, Tint::Text}, {took, Tint::Text}}, 1);
	}
	rows.Fact("FG", Tint::Upscaler, f.running.frame_generation.name.empty() ? "off" : (f.generator.empty() ? "" : f.generator + " ") + StateText(f.running.frame_generation));
}

void LinkRows(Rows& rows, const Figures& figures, Level level, bool steady) {
	if (!figures.link) {
		return;
	}
	const auto& f  = *figures.link;
	const auto  ms = [](const std::optional<Libs::Link::Times>& t, int digits) { return t ? Text("%.*f ms", digits, t->middle_us / 1000.0) : std::string(); };
	rows.Fact("Link", Tint::Link, {{ms(f.total, 0), Tint::Text}, {f.total && f.total->worst_us != 0 ? Text("worst %d", Rounded(f.total->worst_us / 1000.0)) : "", Tint::Dim}});
	rows.Fact("Stream", Tint::Link, {{Mbit(f), StreamTint(f)}});
	const auto troubles = [&] {
	if (const auto lost = f.dropped.All(); lost != 0) {
		rows.Fact("Lost", Tint::Link, {{Text("%llu a second", static_cast<unsigned long long>(lost)), Tint::Hot}});
	}
	switch (figures.link_limit) {
		case Libs::Link::Limit::Network: rows.Fact("Slowed by", Tint::Link, "the network"); break;
		case Libs::Link::Limit::Device: rows.Fact("Slowed by", Tint::Link, "the device"); break;
		case Libs::Link::Limit::Game: rows.Fact("Slowed by", Tint::Link, "the game"); break;
		case Libs::Link::Limit::None: break;
	}
	};
	if (!steady) {
		troubles();
	}
	if (f.headset) {
		rows.Fact("Headset", Tint::Link, Text("%u a second", f.headset->per_second));
		rows.Fact("Pose age", Tint::Link, ms(f.headset->pose, 0), 0.5f);
	}
	if (level == Level::Full) {
		rows.Fact("Encode", Tint::Link, ms(f.encode, 1), 1.3f);
		rows.Fact("Network", Tint::Link, ms(f.network, 1), 1.3f);
		rows.Fact("App", Tint::Link, ms(f.display, 1), 1.3f);
		rows.Fact("Input", Tint::Link, ms(f.input, 1), 1.3f);
	}
	if (steady) {
		troubles();
	}
}

void DeveloperRows(Rows& rows, const Judge& judge, const Figures& f) {
	const auto&        shown  = judge.All();
	const auto&        titles = judge.Frames();
	std::vector<float> frames;
	uint32_t           late = 0, all = 0;
	for (uint64_t i = titles.After(judge.Seen() - SHOWN_FOR); i < titles.End(); i++) {
		frames.push_back(titles[i].ms);
	}
	for (uint64_t i = shown.After(judge.Seen() - SHOWN_FOR); i < shown.End(); i++) {
		all++;
		late += shown[i].late ? 1 : 0;
	}
	rows.Next();
	if (!frames.empty()) {
		const auto at = frames.begin() + static_cast<ptrdiff_t>(std::min(frames.size() - 1, frames.size() * 95 / 100));
		std::nth_element(frames.begin(), at, frames.end());
		rows.Fact("Frames", Tint::Fps, Text("95 %% under %.1f ms", static_cast<double>(*at)), 1.5f);
		const auto low = frames.begin() + static_cast<ptrdiff_t>(std::min(frames.size() - 1, frames.size() * 99 / 100));
		std::nth_element(at, low, frames.end());
		rows.Fact("1 % low", Tint::Fps, *low > 0 ? Text("%.0f fps", 1000.0 / static_cast<double>(*low)) : "", 1.45f);
		rows.Fact("Longest", Tint::Fps, Text("%.1f ms", static_cast<double>(*std::max_element(low, frames.end()))), 1.95f);
	}
	rows.Fact("Late", Tint::Fps, late != 0 ? Text("%.1f %%", 100.0 * late / all) : "", 1.55f);
	rows.Next();
	rows.Fact("Display", Tint::Dim, f.refresh_hz > 0 ? Text("%.0f Hz", f.refresh_hz) + (f.vrr ? " VRR" : "") + (f.hdr ? " HDR" : " SDR") : "", 1.6f);
	rows.Fact("Limit", Tint::Dim, f.frame_limit > 0 && (f.refresh_hz <= 0 || f.frame_limit < f.refresh_hz) ? Text("%.0f fps", f.frame_limit) : "", 1.8f);
}

std::string ClockOf(double second_of_day) {
	constexpr int DAY = 86400;
	const int     s   = (static_cast<int>(std::floor(std::fmod(second_of_day, DAY))) + DAY) % DAY;
	return Text("%02d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
}

void TroubleRows(Rows& rows, const Judge& judge, const Figures& f, bool apart) {
	const auto list = judge.List();
	rows.Next();
	for (size_t i = 0; i < list.size(); i++) {
		auto& row = rows.Add(Row::Kind::Trouble, TroubleText(list[i].trouble));
		row.at    = f.began ? ClockOf(*f.began + list[i].at / 1000) : "";
		row.fresh = list[i].fresh;
		row.goes  = i == 0 ? 2.5f : 8.0f + static_cast<float>(i); // (the oldest goes first)
	}
	if (apart) {
		const auto gaps = judge.UnevenGaps();
		rows.Fact("Real", Tint::Dim, Text("after %.1f ms", gaps.real))->mark    = PictureKind::Real;
		rows.Fact("FG", Tint::Dim, Text("after %.1f ms", gaps.generated))->mark = PictureKind::Generated;
	} else if (judge.Now().word == Word::Uneven || std::ranges::any_of(list, [](const Told& t) { return t.fresh; })) {
		rows.Fact("Cause", Tint::Dim, "not known", 4);
	}
}

// No gap at an end, also of a column, or beside another one.
void Tidy(std::vector<Row>& rows) {
	for (size_t i = rows.size(); i > 0; i--) {
		if (rows[i - 1].kind == Row::Kind::Gap && (i == rows.size() || i == 1 || rows[i].kind == Row::Kind::Gap || rows[i].second != rows[i - 2].second)) {
			rows.erase(rows.begin() + static_cast<ptrdiff_t>(i - 1));
		}
	}
}

struct TwoParts {
	std::vector<Row> rows;
	size_t           first = 0; // after the machine's
};
// `steady`: what comes and goes stands below what is always there.
TwoParts PanelRows(const Judge& judge, const Figures& figures, Level level, bool steady) {
	const bool apart = judge.Now().word == Word::FgUneven;
	Rows       rows;
	if (judge.All().End() != 0) {
		auto& graph  = rows.Add(Row::Kind::Graph);
		graph.legend = level == Level::Panel || (judge.Generated() != 0 && !apart);
		graph.apart  = apart;
	}
	MachineRows(rows, judge, figures, level);
	const size_t first = rows.Count();
	rows.Next();
	PictureRows(rows, figures);
	rows.Next();
	LinkRows(rows, figures, level, steady);
	if (level == Level::Full) {
		DeveloperRows(rows, judge, figures);
	}
	TroubleRows(rows, judge, figures, apart);
	rows.Next();
	rows.Fact("Game", Tint::Dim, {{figures.title, Tint::Dim}}, 0.3f);
	rows.Fact("Build", Tint::Dim, {{figures.build, Tint::Dim}}, 0.4f);
	return {rows.Take(), first};
}

} // namespace

float WidthOf(const Piece& piece, const Measure& measure) {
	switch (piece.kind) {
		case Piece::Kind::Text: return piece.before + std::max(measure(piece.text, Arranged::HEAD_SIZE), piece.place.empty() ? 0 : measure(piece.place, Arranged::HEAD_SIZE));
		case Piece::Kind::Sign: return piece.before + Arranged::SIGN;
		case Piece::Kind::Rule: return piece.before + Arranged::RULE;
		case Piece::Kind::Graph: return piece.before + Arranged::GRAPH_WIDTH;
	}
	return 0;
}

float WidthOf(const std::vector<Group>& head, const Measure& measure) {
	float width = head.empty() ? 0 : Arranged::GROUP_GAP * static_cast<float>(head.size() - 1);
	for (const auto& group: head) {
		for (const auto& piece: group.pieces) {
			width += WidthOf(piece, measure);
		}
	}
	return width;
}

std::vector<Group> Head(const Judge& judge, const Figures& figures, Level level, const Measure& measure, float size) {
	std::vector<Group> head;
	const auto         rate = judge.Rate();
	head.push_back(One(Words(rate ? std::to_string(*rate) : "–", Tint::Text)));
	head[0].pieces.push_back(Words("fps", Tint::Fps, 6));
	if (judge.Generated() != 0) {
		head[0].pieces.push_back(Words(Text("+%d", judge.Generated()), Tint::Dim, 9));
	}
	if (judge.IsPaused()) { // (what stands there is from before)
		head.push_back(One(Words("paused", Tint::Dim)));
	} else if (judge.Now()) {
		head.push_back(TroubleGroup(TroubleText(judge.Now())));
	} else if (const auto limit = judge.Limit(level); limit != RateLimit::None) {
		head.push_back(One(Words(LimitText(limit), Tint::Dim)));
	}
	if (level != Level::Line && level != Level::Bar) {
		AddLink(head, judge, figures, level);
		return head;
	}

	const auto wide  = [&](float most) { return measure && std::ceil(WidthOf(head, measure) + 2 * Arranged::PAD) > most; };
	auto       parts = TailParts(figures.running);
	const auto tail  = static_cast<ptrdiff_t>(head.size());
	if (!parts.empty()) {
		head.push_back(TailGroup(parts));
	}
	const auto unreason = [&](float most) {
		for (size_t i = parts.size(); i > 0 && wide(most); i--) {
			parts[i - 1].text.resize(std::min(parts[i - 1].text.size(), parts[i - 1].text.find(": ")));
			head[static_cast<size_t>(tail)] = TailGroup(parts);
		}
	};
	const auto shorten = [&](float most) { // the last resort, reasons first, then what is not as asked: a trouble and a weak link come before it, and the panels have it all
		unreason(most);
		if (!parts.empty() && wide(most)) {
			head.erase(head.begin() + tail);
		}
	};
	if (level == Level::Line) {
		AddLink(head, judge, figures, level);
		if (figures.heat == Warn::Hot) {
			head.push_back(One(Words("GPU hot", Tint::Hot)));
		}
		// Too wide: the upscaler's name goes, then how long the trouble was. What is not as asked stays.
		if (wide(LINE_MOST) && std::erase_if(parts, [](const Part& p) { return p.upscaler && !p.differs; }) != 0) {
			head.erase(head.begin() + tail);
			if (!parts.empty()) {
				head.insert(head.begin() + tail, TailGroup(parts));
			}
		}
		if (wide(LINE_MOST) && judge.Now() && !judge.IsPaused()) {
			head[1] = TroubleGroup(TroubleText(judge.Now(), false));
		}
		shorten(LINE_MOST);
		return head;
	}

	const auto& f     = figures;
	const auto  share = GpuShare(judge, f);
	AddFigure(head, "GPU", Tint::Gpu,
	          {{share ? Percent(*share * 100) : "", Tint::Text}, {Degrees(f.gpu_celsius), TintOf(f.heat)}, {f.heat == Warn::Hot && f.gpu_mhz ? Text("%.0f MHz", *f.gpu_mhz) : "", Tint::Hot}}, 5);
	AddFigure(head, "CPU", Tint::Cpu, {{Percent(f.cpu_percent), Tint::Text}, {Degrees(f.cpu_celsius), Tint::Text}}, 3);
	AddFigure(head, "Free", Tint::Free, {{Free(f), TintOf(f.memory)}}, 4);
	AddLink(head, judge, figures, size > 1.5f ? Level::Line : level); // (without its Mbit/s)
	if (judge.All().End() != 0) {
		head.push_back(One(Mark(Piece::Kind::Rule), 2));
		head.back().pieces.push_back(Mark(Piece::Kind::Graph));
	}
	if (!f.clock.empty()) {
		head.push_back(One(Words(f.clock, Tint::Dim), 1));
	}
	const float most = (f.link && f.link->headset ? BAR_MOST_HEADSET : BAR_MOST) / std::max(size, 1.0f);
	const auto  drop = [&](int from, int to) {
		for (int turn = from; turn <= to && wide(most); turn++) {
			std::erase_if(head, [turn](const Group& g) { return g.goes == turn; });
		}
	};
	drop(1, 3);
	if (size > 1) { // (in the design's size there is room for these two)
		unreason(most);
		drop(4, 5);
		if (wide(most) && judge.Now() && !judge.IsPaused()) {
			head[1] = TroubleGroup(TroubleText(judge.Now(), false));
		}
	}
	shorten(most);
	return head;
}

std::string TextOf(const std::vector<Group>& head) {
	std::string text;
	for (const auto& group: head) {
		bool first = !text.empty();
		for (const auto& piece: group.pieces) {
			switch (piece.kind) {
				case Piece::Kind::Text: text += (first ? "  " : text.empty() || text.ends_with(' ') ? "" : " ") + piece.text; break;
				case Piece::Kind::Sign: text += " ▲"; break;
				case Piece::Kind::Rule: text += " | "; break;
				case Piece::Kind::Graph: text += "(graph)"; break;
			}
			first = false;
		}
	}
	return text;
}

std::string LineText(const Judge& judge, const Running& running, Level level) {
	Figures figures;
	figures.running = running;
	return TextOf(Head(judge, figures, level, {}));
}

float Arranged::HeightOf(const Row& row) const {
	switch (row.kind) {
		case Row::Kind::Graph: return (pitch < 33 ? 84.0f : 92.0f) + (row.legend ? 26.0f : 0.0f);
		case Row::Kind::Gap: return 13;
		case Row::Kind::Fact:
		case Row::Kind::Trouble: break;
	}
	return pitch;
}

float Arranged::Area() const {
	constexpr float WHOLE = 2; // (its edges come to whole pixels, and a smoothed one reaches a little into the next)
	return (width + SHADOW + std::min(x, SHADOW) + WHOLE) * (height + SHADOW + SHADOW_DOWN + std::min(y, SHADOW - SHADOW_DOWN) + WHOLE);
}

namespace {

// So much of a text as has room, with "…" in place of the rest; empty: that would be less than three letters.
std::string Cut(std::string text, float size, float room, const Measure& measure) {
	if (measure(text, size) <= room) {
		return text;
	}
	while (!text.empty()) {
		while (!text.empty() && (static_cast<unsigned char>(text.back()) & 0xC0u) == 0x80u) {
			text.pop_back();
		}
		if (!text.empty()) {
			text.pop_back();
		}
		while (text.ends_with(' ')) {
			text.pop_back();
		}
		if (measure(text + "…", size) <= room) {
			break;
		}
	}
	return text.size() < 3 ? std::string() : text + "…";
}

// What is too much goes from the end.
void FitLine(std::vector<Group>& line, float room, const Measure& measure) {
	while (!line.empty() && WidthOf(line, measure) > room) {
		auto& pieces = line.back().pieces;
		auto& last   = pieces.back();
		last.place.clear();
		const float over = WidthOf(line, measure) - room;
		if (over <= 0) {
			return;
		}
		if (last.kind == Piece::Kind::Text) {
			if (auto cut = Cut(last.text, Arranged::HEAD_SIZE, measure(last.text, Arranged::HEAD_SIZE) - over, measure); !cut.empty()) {
				last.text = std::move(cut);
				return;
			}
		}
		pieces.pop_back();
		while (!pieces.empty() && (pieces.back().kind == Piece::Kind::Rule || pieces.back().kind == Piece::Kind::Sign || pieces.back().text == "·")) { // (they stand before something)
			pieces.pop_back();
		}
		if (pieces.empty()) {
			line.pop_back();
		}
	}
}

// What the display has in one line, in up to three. What changes all the time has a place of its own width: nothing moves with it.
std::vector<Group> DockedHead(const Judge& judge, const Figures& f, Level level, const Measure& measure, float room, float corner) {
	std::array<std::vector<Group>, 3> lines;
	auto&                             first = lines[0];
	first                                   = Head(judge, f, Level::Fps, {});
	first[0].pieces[0].place                = "000";
	if (level == Level::Line || level == Level::Bar) { // it has a place of its own there
		std::erase_if(first, [](const Group& group) { return std::ranges::any_of(group.pieces, [](const Piece& piece) { return piece.text == "Link"; }); });
	}
	const auto tail                         = [&](std::vector<Group>& line) {
        if (const auto parts = TailParts(f.running); !parts.empty()) {
            line.push_back(TailGroup(parts));
        }
	};
	const auto figure = [](std::vector<Group>& line, const char* label, Tint hue, std::vector<Row::Value> values) {
		AddFigure(line, label, hue, std::move(values));
	};
	if (level == Level::Line) {
		AddLink(lines[1], judge, f, level);
		tail(lines[1]);
	} else if (level == Level::Bar) {
		tail(first);
		const auto share = GpuShare(judge, f);
		figure(lines[1], "GPU", Tint::Gpu, {{share ? Percent(*share * 100) : "–", Tint::Text, A_LOAD}, {Degrees(f.gpu_celsius), TintOf(f.heat), A_HEAT}});
		figure(lines[1], "CPU", Tint::Cpu, {{Percent(f.cpu_percent), Tint::Text, A_LOAD}, {Degrees(f.cpu_celsius), Tint::Text, A_HEAT}});
		figure(lines[1], "Free", Tint::Free, {{Free(f), TintOf(f.memory)}});
		if (judge.All().End() != 0) {
			lines[2].push_back(One(Mark(Piece::Kind::Graph)));
		}
		AddLink(lines[2], judge, f, level);
	}
	std::vector<Group> head;
	for (size_t i = 0; i < lines.size(); i++) {
		auto& line = lines[i];
		if (!line.empty() && line[0].pieces.size() > 1 && line[0].pieces[0].kind == Piece::Kind::Rule) { // (nothing is before it)
			line[0].pieces.erase(line[0].pieces.begin());
		}
		FitLine(line, i == 0 ? room - corner : room, measure);
		for (auto& group: line) {
			group.line = static_cast<int>(i);
			head.push_back(std::move(group));
		}
	}
	return head;
}

// At a hand or a sleeve: as large as its level is, whatever it has to say.
Arranged ArrangeDocked(const Judge& judge, const Figures& figures, Level level, const Measure& measure) {
	// From the left of the text, and of the second column: by the longest label that there is, so that the values stand in the same place whatever is shown.
	const float VALUES = std::max(112.0f, std::ceil(measure("GPU memory", Arranged::ROW_SIZE)) + 12), SECOND = VALUES + 254, SECOND_VALUES = 124;
	Arranged        a;
	const auto      size = DockSizeOf(level);
	a.x = a.y           = Arranged::DOCKED_AT;
	a.width             = size.width;
	a.height            = size.height;
	a.round             = HEADSET_ROUND;
	a.left = a.top      = false;
	a.corner            = level >= Level::Bar ? figures.clock : "";
	const float room    = a.TextRight() - a.TextLeft();
	a.head              = DockedHead(judge, figures, level, measure, room, a.corner.empty() ? 0 : measure(a.corner, Arranged::ROW_SIZE) + Arranged::GROUP_GAP);
	if (level < Level::Panel) {
		return a;
	}
	a.pitch         = level == Level::Full ? 29 : a.pitch;
	a.values        = VALUES;
	a.second        = SECOND;
	a.second_values = SECOND_VALUES;
	auto [rows, first] = PanelRows(judge, figures, level, true); // the machine; what is made of the picture, the link and what went wrong are the second column
	a.rows             = std::move(rows);
	for (size_t i = first; i < a.rows.size(); i++) {
		a.rows[i].second = true;
	}
	Tidy(a.rows);
	const float lowest = a.height - Arranged::HEAD_HEIGHT - 10;
	for (const bool second: {false, true}) {
		const auto high = [&] {
			float sum = 0;
			for (const auto& row: a.rows) {
				sum += row.second == second ? a.HeightOf(row) : 0;
			}
			return sum;
		};
		while (high() > lowest) {
			const auto goes = [second](const Row& row) { return row.second != second || row.kind == Row::Kind::Gap || row.kind == Row::Kind::Graph ? -1.0f : row.goes; };
			const auto most = std::max_element(a.rows.rbegin(), a.rows.rend(), [&](const Row& l, const Row& r) { return goes(l) < goes(r); }); // of the same, the last
			if (most == a.rows.rend() || goes(*most) < 0) {
				break;
			}
			a.rows.erase(std::next(most).base());
			Tidy(a.rows);
		}
	}
	const auto wide = [&measure](std::string_view text) { return measure(text, Arranged::ROW_SIZE); };
	for (auto& row: a.rows) {
		const float across = row.second ? room - SECOND : SECOND - Arranged::BETWEEN;
		if (row.kind == Row::Kind::Trouble) {
			row.label = Cut(std::move(row.label), Arranged::ROW_SIZE, across - 24 - Arranged::GROUP_GAP - wide(row.at), measure);
		} else if (row.kind == Row::Kind::Fact && !row.values.empty()) {
			if (!row.brief.empty()) {
				row.values[0].text = std::exchange(row.brief, {});
			}
			const auto size = [&wide](const Row::Value& value) { return std::max(wide(value.text), wide(value.place)); };
			float      over = Arranged::VALUE_GAP * static_cast<float>(row.values.size() - 1) - (across - (row.second ? SECOND_VALUES : VALUES));
			for (const auto& value: row.values) {
				over += size(value);
			}
			if (over > 0) { // the longest one is the one in words
				auto&       longest = *std::ranges::max_element(row.values, {}, size);
				const float room    = size(longest) - over;
				longest.place.clear();
				longest.text = Cut(std::move(longest.text), Arranged::ROW_SIZE, room, measure);
			}
		}
	}
	return a;
}

} // namespace

Arranged Arrange(const Judge& judge, const Figures& figures, Level level, const Measure& measure, const Place& place) {
	if (place.docked) {
		return ArrangeDocked(judge, figures, level, measure);
	}
	const float size = place.size;
	Arranged    a;
	a.head           = Head(judge, figures, level, measure, size);
	const float head = WidthOf(a.head, measure) + 2 * Arranged::PAD;
	a.width          = std::ceil(head);
	a.height         = Arranged::HEAD_HEIGHT;
	const bool in_headset = figures.link && figures.link->headset && !place.apart; // also there
	if (in_headset) {
		a.x     = HEADSET_X / size;
		a.y     = HEADSET_Y / size;
		a.round = HEADSET_ROUND;
	}
	// (KytyLink's app has a sign for a weak network in the upper right corner, 16 to 50. It is there for seconds, and nobody here is told when:
	// no room is kept for it.)
	if (AtCenter(place.at)) {
		a.x = Arranged::SHADOW; // (one on both sides)
	}
	if (place.marks && !in_headset) {
		a.x = AtCenter(place.at) || AtRight(place.at) ? a.x : BESIDE_BAR / size;
		a.y = AtBottom(place.at) ? a.y : UNDER_STRIP / size;
	}
	// Until `put`, `x` and `y` are how far it is from the edges. It gets higher by what the text keeps from the one that it touches.
	const bool right = AtRight(place.at), center = AtCenter(place.at), bottom = AtBottom(place.at);
	a.left              = !right && !center && a.x <= 0;
	a.right             = right && a.x <= 0;
	const float edge = a.y <= 0 ? Arranged::EDGE : 0;
	a.height += edge;
	const auto put = [&] {
		const float room = place.width / size - a.width;
		a.x              = right ? room - a.x : center ? room / 2 : a.x;
		a.top    = !bottom && a.y <= 0;
		a.bottom = bottom && a.y <= 0;
		a.y      = bottom ? place.height / size - a.height - a.y : a.y;
	};
	if (level != Level::Panel && level != Level::Full) {
		put();
		return a;
	}

	a.pitch  = level == Level::Full ? 29 : a.pitch;
	a.rows   = PanelRows(judge, figures, level, false).rows;
	a.corner = figures.clock;

	const auto wide = [&measure](std::string_view text) { return measure(text, Arranged::ROW_SIZE); };
	const auto fit = [&] {
		float label = LABEL_LEAST, value = 0, trouble = 0, height = 0;
		for (const auto& row: a.rows) {
			height += a.HeightOf(row);
			if (row.kind == Row::Kind::Trouble) {
				trouble = std::max(trouble, 24 + wide(row.label) + Arranged::GROUP_GAP + wide("00:00:00") + 2 * Arranged::PAD);
			} else if (row.kind == Row::Kind::Fact) {
				label      = std::max(label, wide(row.label) + (row.mark ? 18 : 0));
				float have = row.columns.empty() ? Arranged::VALUE_GAP * static_cast<float>(row.values.size() - 1) : static_cast<float>(row.columns.size()) * Arranged::COLUMN;
				for (const auto& v: row.values) {
					have += std::max(wide(v.text), wide(v.place));
				}
				value = std::max({value, have, row.widest.empty() ? 0 : wide(row.widest)});
			}
		}
		const float top = head + (a.corner.empty() ? 0 : wide(a.corner) + Arranged::GROUP_GAP);
		a.height        = Arranged::HEAD_HEIGHT + 10 + edge + height;
		a.values        = label + 20;
		a.width         = std::ceil(std::max({PANEL_LEAST, top, trouble, a.values + value + 2 * Arranged::PAD}));
	};
	fit();
	const float largest = DISPLAY_WIDTH * DISPLAY_HEIGHT / static_cast<float>(LargestPart(size)) / (size * size);
	const float lowest  = DISPLAY_HEIGHT / size - Arranged::SHADOW - Arranged::SHADOW_DOWN - 1;
	while (a.Area() >= largest || a.y + a.height > lowest) {
		if (const auto longer = std::ranges::find_if(a.rows, [](const Row& row) { return !row.brief.empty(); }); longer != a.rows.end()) {
			longer->values[0].text = std::exchange(longer->brief, {});
			longer->widest         = longer->brief_widest;
			fit();
			continue;
		}
		const auto most = std::max_element(a.rows.rbegin(), a.rows.rend(), [](const Row& l, const Row& r) { return l.goes < r.goes; }); // of the same, the last
		if (most != a.rows.rend() && most->goes > 0) {
			a.rows.erase(std::next(most).base());
		} else if (!a.corner.empty()) { // (what follows happens in a wide font only)
			a.corner.clear();
		} else if (const auto last = std::ranges::find_if(a.rows.rbegin(), a.rows.rend(), [](const Row& row) { return row.kind == Row::Kind::Fact; }); last != a.rows.rend()) {
			a.rows.erase(std::next(last).base());
		} else {
			break;
		}
		Tidy(a.rows);
		fit();
	}
	put();
	return a;
}

Graph MakeGraph(const Judge& judge, float width, float height, bool apart) {
	Graph        graph;
	const auto&  all = judge.All();
	const double now = std::max(judge.Seen(), all.End() != all.Begin() ? all[all.End() - 1].at : 0.0), top = std::max(2.3 * judge.Beat(), 1.5 * judge.LongestUsual());
	if (top <= 0) {
		return graph;
	}
	const auto across = [&](double at) { return width * static_cast<float>(std::clamp(1 - (now - at) / SHOWN_FOR, 0.0, 1.0)); };
	const auto down   = [&](double ms) { return height - height * static_cast<float>(std::min(ms, top) / top); };
	if (apart) {
		const auto gaps = judge.UnevenGaps();
		graph.lines_ms  = {gaps.real, gaps.generated};
	} else {
		graph.lines_ms = {judge.Beat()};
	}
	for (const double ms: graph.lines_ms) {
		graph.lines_y.push_back(down(ms));
	}
	const auto     late  = [&all](uint64_t i) { return i >= all.Begin() && i < all.End() && all[i].late; };
	const uint64_t first = all.After(now - SHOWN_FOR);
	graph.marks.reserve(all.End() - first);
	for (uint64_t i = first; i < all.End(); i++) {
		const auto& p = all[i];
		const float x = across(p.at), y = down(p.ms);
		if (p.late) { // a block as wide and as high as it stood
			const float wide = std::max(2.0f, x - across(p.at - p.ms));
			const bool  row  = (i > 0 && late(i - 1)) || late(i + 1);
			graph.marks.push_back({x - wide, y, wide, height - y, Tint::Near, row || wide > 5 ? 0.30f : 0.9f});
			graph.marks.push_back({x - wide, y, wide, 2, Tint::Near, 1});
		} else if (p.kind == PictureKind::Generated) {
			graph.marks.push_back({x - 3, y - 0.75f, 5, 1.5f, Tint::Generated, 1});
		} else {
			graph.marks.push_back({x - 1.1f, y - 1.1f, 2.2f, 2.2f, Tint::Real, 1});
		}
	}
	return graph;
}

bool Rest::Still(const std::string& line, double now) {
	if (line != m_line) {
		m_line  = line;
		m_since = now;
	}
	return now - m_since >= STILL_AFTER;
}

Rest::Off Rest::Wander(double now) {
	constexpr Off STEPS[] = {{0, 0}, {4, 0}, {4, 1.5f}, {0, 1.5f}};
	return STEPS[static_cast<uint64_t>(std::max(0.0, now) / WANDERS) % std::size(STEPS)];
}

} // namespace Libs::Graphics::OverlayRules
