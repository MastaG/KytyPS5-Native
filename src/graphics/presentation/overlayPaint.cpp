#include "graphics/presentation/overlayPaint.h"

#include "imgui_internal.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Libs::Graphics::OverlayRules {

namespace {

// ImGui sizes a font by its ascent and descent together, the layout by its em. DejaVu's: 1901 and 483 of 2048.
constexpr float OF_EM = 2384.0f / 2048.0f;
constexpr float BASELINE_HEAD = 26, BASELINE_ROW = 22;

constexpr ImU32 PANEL = IM_COL32(22, 25, 33, 230), HAIR = IM_COL32(174, 179, 187, 77), TRACK = IM_COL32(174, 179, 187, 66);

// Steam's hues for its own overlay, lighter, so that they can be read on the panel.
ImU32 ColorOf(Tint tint) {
	switch (tint) {
		case Tint::Text: return IM_COL32(0xD6, 0xD8, 0xDC, 255);
		case Tint::Dim: return IM_COL32(0xAE, 0xB3, 0xBB, 255);
		case Tint::Fps: return IM_COL32(0xF0, 0x8C, 0x88, 255);
		case Tint::Upscaler: return IM_COL32(0xBF, 0x97, 0xDD, 255);
		case Tint::Gpu: return IM_COL32(0x5C, 0xC4, 0x8D, 255);
		case Tint::Cpu: return IM_COL32(0x62, 0xB5, 0xE5, 255);
		case Tint::Free: return IM_COL32(0xE0, 0x8D, 0xB6, 255);
		case Tint::Link: return IM_COL32(0xBC, 0xCB, 0x6A, 255);
		case Tint::Real: return IM_COL32(0x7F, 0xE0, 0x8A, 255);
		case Tint::Generated: return IM_COL32(0x8F, 0xC0, 0xEA, 255);
		case Tint::Near: return IM_COL32(0xF0, 0xB4, 0x4A, 255);
		case Tint::Hot: return IM_COL32(0xFF, 0x5B, 0x4A, 255);
	}
	return 0;
}

ImU32 Faded(ImU32 color, float alpha) {
	return (color & ~IM_COL32_A_MASK) | static_cast<ImU32>(std::lround(static_cast<float>(color >> IM_COL32_A_SHIFT) * alpha)) << IM_COL32_A_SHIFT;
}

class Painter {
public:
	Painter(ImDrawList* draw, ImFont* font, float scale): m_draw(draw), m_font(font), m_scale(scale) {}

	[[nodiscard]] float Px(float v) const { return std::round(v * m_scale); }
	[[nodiscard]] float Width(std::string_view text, float size) const { return TextWidth(m_font, text, size * m_scale) / m_scale; }
	void Text(std::string_view text, float x, float baseline, float size, ImU32 color) const {
		const float px = size * m_scale * OF_EM;
		m_draw->AddText(m_font, px, {Px(x), Px(baseline) - std::round(m_font->GetFontBaked(px)->Ascent)}, color, text.data(), text.data() + text.size());
	}
	void TextTo(std::string_view text, float right, float baseline, float size, ImU32 color) const { Text(text, right - Width(text, size), baseline, size, color); }
	void Box(float x, float y, float width, float height, ImU32 color) const { // at least a pixel
		const ImVec2 at {Px(x), Px(y)};
		m_draw->AddRectFilled(at, {at.x + std::max(1.0f, Px(width)), at.y + std::max(1.0f, Px(height))}, color);
	}
	void Sign(float x, float baseline, float size, ImU32 color, bool hollow = false) const {
		const float  in = hollow ? 1.0f : 0.0f;
		const ImVec2 a {(x + in) * m_scale, (baseline - in) * m_scale}, b {(x + size - in) * m_scale, a.y}, c {(x + size / 2) * m_scale, (baseline - size * 0.9f + in) * m_scale};
		if (hollow) {
			m_draw->AddTriangle(a, b, c, color, 1.8f * m_scale);
		} else {
			m_draw->AddTriangleFilled(a, b, c, color);
		}
	}
	// Square where it touches the display's edge.
	void Panel(const Arranged& a) const {
		const ImVec2      low {Px(a.x), Px(a.y)}, high {Px(a.x + a.width), Px(a.y + a.height)};
		ImDrawFlags       round = (a.top || a.left ? 0 : ImDrawFlags_RoundCornersTopLeft) | (a.top || a.right ? 0 : ImDrawFlags_RoundCornersTopRight) |
		                    (a.bottom || a.left ? 0 : ImDrawFlags_RoundCornersBottomLeft) | (a.bottom || a.right ? 0 : ImDrawFlags_RoundCornersBottomRight);
		for (const float out: {Arranged::SHADOW, 4.0f, 2.0f}) { // (soft enough: three steps on a tenth of the light each)
			m_draw->AddRectFilled({low.x - Px(out), low.y - Px(out - Arranged::SHADOW_DOWN)}, {high.x + Px(out), high.y + Px(out + Arranged::SHADOW_DOWN)}, IM_COL32(0, 0, 0, 24), Px(a.round + out), round);
		}
		m_draw->AddRectFilled(low, high, PANEL, Px(a.round), round);
	}
	void Marks(const Graph& graph, float x, float y, float width, float height) const {
		Box(x, y + height, width, 1, HAIR);
		if (graph.lines_y.size() == 1) {
			Box(x, y + graph.lines_y[0], width, 1, HAIR);
		}
		for (const auto& mark: graph.marks) { // (not on whole pixels: they are smaller than two, and move by less)
			const ImVec2 at {std::max(x, x + mark.x) * m_scale, (y + mark.y) * m_scale};
			m_draw->AddRectFilled(at, {(x + mark.x + mark.width) * m_scale, (y + mark.y + mark.height) * m_scale}, Faded(ColorOf(mark.tint), mark.alpha));
		}
	}

private:
	ImDrawList* m_draw;
	ImFont*     m_font;
	float       m_scale;
};

constexpr float LEGEND_REAL = 11, LEGEND_FG = 16;
constexpr float GRAPH_TOP = 8, GRAPH_HEIGHT = 64;

float Axis(const std::vector<double>& lines, const Measure& measure) {
	float most = 0;
	for (const double ms: lines) {
		most = std::max(most, measure(std::to_string(std::lround(ms)) + " ms", Arranged::ROW_SIZE));
	}
	return most + 12;
}

void PaintHead(const Painter& p, const Painting& painting, float x, float baseline) {
	const auto& a       = painting.arranged;
	const auto  measure = [&p](std::string_view text, float size) { return p.Width(text, size); };
	const float left    = x;
	int         line    = 0;
	for (const auto& group: a.head) {
		if (group.line != line) {
			x = left;
			baseline += Arranged::LINE_HEIGHT * static_cast<float>(group.line - std::exchange(line, group.line));
		}
		for (const auto& piece: group.pieces) {
			const float at = x + piece.before;
			switch (piece.kind) {
				case Piece::Kind::Text: p.Text(piece.text, at, baseline, Arranged::HEAD_SIZE, ColorOf(a.still && &piece == a.head[0].pieces.data() ? Tint::Dim : piece.tint)); break;
				case Piece::Kind::Sign: p.Sign(at, baseline - 0.5f, Arranged::SIGN, ColorOf(Tint::Near)); break;
				case Piece::Kind::Rule: p.Box(at - 4, baseline - 17, 1, 17, HAIR); break;
				case Piece::Kind::Graph: p.Marks(painting.in_head, at, baseline - 21, Arranged::GRAPH_WIDTH, Arranged::GRAPH_HEIGHT); break;
			}
			x += WidthOf(piece, measure);
		}
		x += Arranged::GROUP_GAP;
	}
}

void PaintGraph(const Painter& p, const Painting& painting, const Row& row, float left, float right, float y) {
	const auto& graph   = painting.in_rows;
	const auto  measure = [&p](std::string_view text, float size) { return p.Width(text, size); };
	const float from    = left + Axis(graph.lines_ms, measure);
	const ImU32 dim     = ColorOf(Tint::Dim);
	p.Marks(graph, from, y + GRAPH_TOP, right - from, GRAPH_HEIGHT);
	// (two that would lie on each other: the later one)
	for (size_t i = graph.lines_y.size() == 2 && std::abs(graph.lines_y[0] - graph.lines_y[1]) < 18 ? 1 : 0; i < graph.lines_y.size(); i++) {
		p.Text(std::to_string(std::lround(graph.lines_ms[i])) + " ms", left, std::min(y + GRAPH_TOP + graph.lines_y[i] + 7, y + 77), Arranged::ROW_SIZE, dim);
	}
	if (!row.legend) {
		return;
	}
	const float base = y + 98;
	if (std::ranges::any_of(graph.marks, [](const GraphMark& m) { return m.tint == Tint::Generated; }) && !row.apart) {
		p.Box(from, base - 9, 5, 5, ColorOf(Tint::Real));
		p.Text("real", from + LEGEND_REAL, base, Arranged::ROW_SIZE, dim);
		const float next = from + LEGEND_REAL + p.Width("real", Arranged::ROW_SIZE) + 20;
		p.Box(next, base - 8, 10, 2.5f, ColorOf(Tint::Generated));
		p.Text("FG", next + LEGEND_FG, base, Arranged::ROW_SIZE, dim);
	} else {
		p.Text("−10 s", from, base, Arranged::ROW_SIZE, dim);
	}
	p.TextTo("now", right, base, Arranged::ROW_SIZE, dim);
}

void PaintRow(const Painter& p, const Painting& painting, const Row& row, float left, float right, float y) {
	const float base = y + BASELINE_ROW;
	if (row.kind == Row::Kind::Graph) {
		PaintGraph(p, painting, row, left, right, y);
	} else if (row.kind == Row::Kind::Trouble) {
		p.Sign(left, base - 0.5f, 14, ColorOf(row.fresh ? Tint::Near : Tint::Dim), !row.fresh);
		p.Text(row.label, left + 24, base, Arranged::ROW_SIZE, ColorOf(Tint::Text));
		p.TextTo(row.at, right, base, Arranged::ROW_SIZE, ColorOf(Tint::Dim));
	} else if (row.kind == Row::Kind::Fact) {
		float x = left;
		if (row.mark) {
			if (*row.mark == PictureKind::Real) {
				p.Box(x + 2, base - 10, 5, 5, ColorOf(Tint::Real));
			} else {
				p.Box(x, base - 8.5f, 10, 2.5f, ColorOf(Tint::Generated));
			}
			x += 18;
		}
		p.Text(row.label, x, base, Arranged::ROW_SIZE, ColorOf(row.hue));
		x = left + (row.second ? painting.arranged.second_values : painting.arranged.values);
		for (const auto& value: row.values) {
			p.Text(value.text, x, base, Arranged::ROW_SIZE, ColorOf(value.tint));
			x += std::max(p.Width(value.text, Arranged::ROW_SIZE), p.Width(value.place, Arranged::ROW_SIZE)) + Arranged::VALUE_GAP;
		}
		for (size_t i = 0; i < row.columns.size(); i++) {
			const float at = x + static_cast<float>(i) * Arranged::COLUMN, high = Arranged::COLUMN_HEIGHT * std::clamp(row.columns[i], 0.0f, 1.0f);
			p.Box(at, base + 1 - Arranged::COLUMN_HEIGHT, Arranged::COLUMN - Arranged::COLUMN_GAP, Arranged::COLUMN_HEIGHT, TRACK);
			p.Box(at, base + 1 - high, Arranged::COLUMN - Arranged::COLUMN_GAP, high, ColorOf(Tint::Text));
		}
		if (const float from = x - Arranged::VALUE_GAP + 16; row.bar && right - from > 40) {
			p.Box(from, base - 9, right - from, 4, TRACK);
			p.Box(from, base - 9, (right - from) * static_cast<float>(*row.bar), 4, ColorOf(Tint::Text));
		}
	}
}

} // namespace

float TextWidth(ImFont* font, std::string_view text, float size) {
	return font->CalcTextSizeA(size * OF_EM, FLT_MAX, 0.0f, text.data(), text.data() + text.size()).x;
}

Painting Compose(const Judge& judge, const Figures& figures, Level level, const Measure& measure, const Place& place) {
	Painting painting;
	auto&    a = painting.arranged;
	a          = Arrange(judge, figures, level, measure, place);
	(void)MoveGraph(painting, judge, measure);
	return painting;
}

bool MoveGraph(Painting& painting, const Judge& judge, const Measure& measure) {
	const auto& a     = painting.arranged;
	bool        moved = false;
	for (const auto& group: a.head) {
		if (std::ranges::any_of(group.pieces, [](const Piece& p) { return p.kind == Piece::Kind::Graph; })) {
			painting.in_head = MakeGraph(judge, Arranged::GRAPH_WIDTH, Arranged::GRAPH_HEIGHT, false);
			moved            = true;
		}
	}
	for (const auto& row: a.rows) {
		if (row.kind != Row::Kind::Graph) {
			continue;
		}
		auto lines = std::move(painting.in_rows.lines_ms);
		if (lines.empty()) {
			lines = MakeGraph(judge, 0, GRAPH_HEIGHT, row.apart).lines_ms;
		}
		painting.in_rows = MakeGraph(judge, a.RowsRight() - a.TextLeft() - Axis(lines, measure), GRAPH_HEIGHT, row.apart);
		if (lines.size() == painting.in_rows.lines_ms.size()) { // (their figures change with the others, not with each step)
			painting.in_rows.lines_ms = std::move(lines);
		}
		moved = true;
	}
	return moved;
}

ImVec2 Paint(ImDrawList* draw, const Painting& painting, ImFont* font, float scale) {
	const Painter p(draw, font, scale);
	const auto&   a = painting.arranged;
	p.Panel(a);
	const float left = a.TextLeft() + painting.off.x, right = a.TextRight() + painting.off.x;
	PaintHead(p, painting, left, a.TextTop() + BASELINE_HEAD + painting.off.y);
	if (!a.corner.empty()) {
		p.TextTo(a.corner, a.TextRight(), a.TextTop() + 25, Arranged::ROW_SIZE, ColorOf(Tint::Dim));
	}
	float ys[2];
	ys[0] = ys[1] = a.TextTop() + Arranged::HEAD_HEIGHT + 2 + painting.off.y;
	for (const auto& row: a.rows) {
		float& y = ys[row.second ? 1 : 0];
		PaintRow(p, painting, row, row.second ? left + a.second : left, row.second ? right : a.RowsRight() + painting.off.x, y);
		y += a.HeightOf(row);
	}
	return {p.Px(a.x + a.width), p.Px(a.y + a.height)};
}

} // namespace Libs::Graphics::OverlayRules
