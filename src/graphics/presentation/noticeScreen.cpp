#include "graphics/presentation/noticeScreen.h"

#include "graphics/presentation/qrCode.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <map>
#include <utility>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif

namespace Libs::Graphics {

namespace {

struct Color {
	uint8_t r, g, b;
};
// The Home menu's colours (gameMenu.cpp).
constexpr Color kBack {22, 25, 33}, kText {236, 238, 244}, kGrey {160, 166, 180}, kDim {138, 144, 160}, kBlue {120, 170, 255}, kTrack {42, 47, 59};

std::vector<uint8_t> ReadFile(const std::string& path) {
	std::ifstream in(path, std::ios::binary);
	return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// The next character of UTF-8 text; a byte that is none stands for itself.
uint32_t NextChar(const std::string& s, size_t* at) {
	const auto byte = [&](size_t i) { return i < s.size() ? static_cast<uint8_t>(s[i]) : 0u; };
	const auto b    = byte(*at);
	const int  more = b >= 0xf0 ? 3 : b >= 0xe0 ? 2 : b >= 0xc0 ? 1 : 0;
	uint32_t   c    = more == 3 ? b & 0x07u : more == 2 ? b & 0x0fu : more == 1 ? b & 0x1fu : b;
	for (int i = 1; i <= more; i++) {
		if ((byte(*at + static_cast<size_t>(i)) & 0xc0u) != 0x80u) {
			++*at;
			return b;
		}
		c = c << 6u | (byte(*at + static_cast<size_t>(i)) & 0x3fu);
	}
	*at += static_cast<size_t>(more) + 1;
	return c;
}

class Font {
public:
	explicit Font(const std::string& path): m_file(ReadFile(path)) {
		const int from = m_file.size() > 1024 ? stbtt_GetFontOffsetForIndex(m_file.data(), 0) : -1;
		m_ok           = from >= 0 && Whole(static_cast<size_t>(from)) && stbtt_InitFont(&m_info, m_file.data(), from) != 0;
		if (m_ok) stbtt_GetFontVMetrics(&m_info, &m_ascent, &m_descent, &m_gap);
	}
	[[nodiscard]] bool Ok() const { return m_ok; }
	[[nodiscard]] bool Has(const std::string& text) const {
		for (size_t i = 0; i < text.size();) {
			if (const uint32_t c = NextChar(text, &i); c > 0x20 && stbtt_FindGlyphIndex(&m_info, static_cast<int>(c)) == 0) return false;
		}
		return true;
	}
	[[nodiscard]] float Scale(float px) const { return stbtt_ScaleForMappingEmToPixels(&m_info, px); }
	[[nodiscard]] float Width(const std::string& text, float px) const {
		float x = 0;
		Walk(text, px, [&](int, float at, float advance) { x = at + advance; });
		return x;
	}
	// Where the letters stand in a line box of `height`: the distance from its top to the baseline.
	[[nodiscard]] float Baseline(float px, float height) const {
		const float s = Scale(px);
		return (height - static_cast<float>(m_ascent - m_descent) * s) / 2 + static_cast<float>(m_ascent) * s;
	}
	// One line as coverage, `height` high.
	[[nodiscard]] std::vector<uint8_t> Line(const std::string& text, float px, int width, int height) const {
		std::vector<uint8_t> out(static_cast<size_t>(width) * static_cast<size_t>(height), 0);
		const float          s = Scale(px), base = Baseline(px, static_cast<float>(height));
		Walk(text, px, [&](int glyph, float at, float) {
			int         x0 = 0, y0 = 0, x1 = 0, y1 = 0;
			const float fx = at - std::floor(at), fy = base - std::floor(base);
			stbtt_GetGlyphBitmapBoxSubpixel(&m_info, glyph, s, s, fx, fy, &x0, &y0, &x1, &y1);
			const int w = x1 - x0, h = y1 - y0;
			if (w <= 0 || h <= 0) return;
			std::vector<uint8_t> bitmap(static_cast<size_t>(w) * static_cast<size_t>(h));
			stbtt_MakeGlyphBitmapSubpixel(&m_info, bitmap.data(), w, h, w, s, s, fx, fy, glyph);
			for (int y = 0; y < h; y++) {
				for (int x = 0; x < w; x++) {
					const int to_x = static_cast<int>(std::floor(at)) + x0 + x, to_y = static_cast<int>(std::floor(base)) + y0 + y;
					if (to_x < 0 || to_y < 0 || to_x >= width || to_y >= height) continue;
					auto& to = out[static_cast<size_t>(to_y) * static_cast<size_t>(width) + static_cast<size_t>(to_x)];
					to       = std::max(to, bitmap[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)]);
				}
			}
		});
		return out;
	}

private:
	// Every table lies inside the file: stb_truetype trusts it, and a damaged font must not cost the screen.
	[[nodiscard]] bool Whole(size_t from) const {
		const auto number = [this](size_t at, size_t bytes) {
			size_t v = 0;
			for (size_t i = 0; i < bytes; i++) v = v << 8u | m_file[at + i];
			return v;
		};
		if (from + 12 > m_file.size()) return false;
		const size_t tables = number(from + 4, 2);
		if (tables == 0 || from + 12 + 16 * tables > m_file.size()) return false;
		for (size_t i = 0; i < tables; i++) {
			const size_t entry = from + 12 + 16 * i;
			if (number(entry + 8, 4) + number(entry + 12, 4) > m_file.size()) return false;
		}
		return true;
	}
	template <class F>
	void Walk(const std::string& text, float px, F&& each) const {
		const float s        = Scale(px);
		float       x        = 0;
		int         previous = 0;
		for (size_t i = 0; i < text.size();) {
			const int glyph = stbtt_FindGlyphIndex(&m_info, static_cast<int>(NextChar(text, &i)));
			int       advance = 0, bearing = 0;
			stbtt_GetGlyphHMetrics(&m_info, glyph, &advance, &bearing);
			if (previous != 0) x += s * static_cast<float>(stbtt_GetGlyphKernAdvance(&m_info, previous, glyph));
			each(glyph, x, s * static_cast<float>(advance));
			x += s * static_cast<float>(advance);
			previous = glyph;
		}
	}
	std::vector<uint8_t> m_file;
	stbtt_fontinfo       m_info {};
	bool                 m_ok     = false;
	int                  m_ascent = 0, m_descent = 0, m_gap = 0;
};

// The menu's font first (systemOverlay.cpp), then one for the names it has no letters for.
constexpr const char* kFonts[] = {"/usr/share/fonts/TTF/DejaVuSans.ttf",
                                  "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                                  "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
                                  "/usr/share/fonts/noto/NotoSans-Regular.ttf",
                                  "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
                                  "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"};

struct Texture {
	SDL_Texture* t = nullptr;
	float        w = 0, h = 0;
};

std::string Replace(std::string s, const std::string& what) {
	for (size_t at = s.find(what); at != std::string::npos; at = s.find(what)) s.erase(at, what.size());
	return s;
}

} // namespace

NoticeStatus ReadNotice(const char* path) {
	NoticeStatus  s;
	std::ifstream in(path);
	if (!in) return s;
	s.present = true;
	const std::pair<const char*, std::string*> keys[] = {{"state", &s.state}, {"title", &s.title}, {"text", &s.text}, {"note", &s.note}, {"left", &s.left}, {"again", &s.again}, {"face", &s.face},
	                                                     {"game", &s.game}, {"game_id", &s.game_id}, {"game_version", &s.game_version}, {"log", &s.log}};
	for (std::string line; std::getline(in, line);) {
		const auto eq = line.find('=');
		if (eq == std::string::npos) continue;
		const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
		if (key == "percent") s.percent = std::clamp(std::atoi(value.c_str()), -1, 100);
		if (key == "report") s.report.push_back(value);
		if (key == "flag") s.flags.push_back(value);
		for (const auto& [name, to]: keys) {
			if (key == name) *to = value;
		}
	}
	s.game = Replace(Replace(s.game, "\xc2\xae"), "\xe2\x84\xa2"); // (registered and trademark signs, as in the Home menu)
	return s;
}

std::string NoticeReport(const NoticeStatus& status, const std::string& build, const std::string& driver) {
	std::string out = "KytyPS5-Native " + build;
	for (const auto& line: status.report) {
		if (out.size() + 1 + line.size() <= kNoticeReportBytes) out += "\n" + line;
	}
	if (!driver.empty() && out.size() + 9 + driver.size() <= kNoticeReportBytes) out += "\nDriver: " + driver;
	const std::string kFlags = "\nFlags (without KYTY_): ";
	std::string       flags;
	size_t            taken = 0;
	for (const auto& flag: status.flags) {
		// (room is kept for the count of those left out)
		if (out.size() + kFlags.size() + flags.size() + 1 + flag.size() + 24 > kNoticeReportBytes) break;
		flags += (flags.empty() ? "" : " ") + flag;
		taken++;
	}
	if (taken != 0) out += kFlags + flags;
	if (const size_t left = status.flags.size() - taken; left != 0 && out.size() + 24 <= kNoticeReportBytes) {
		out += (taken != 0 ? " +" : "\nFlags: +") + std::to_string(left) + " more in the log";
	}
	return out;
}

struct NoticeScreen::Impl {
	SDL_Renderer*                                 r = nullptr;
	std::string                                   pictures, build, driver;
	std::vector<std::unique_ptr<Font>>            fonts;
	std::map<std::pair<std::string, int>, Texture> lines;
	std::map<std::string, Texture>                faces;
	enum class Sign : uint8_t { Cross, Circle, None };
	std::map<std::pair<Sign, int>, Texture>       buttons;
	std::string                                   qr_text;
	Texture                                       qr;

	~Impl() {
		for (auto& [key, t]: lines) SDL_DestroyTexture(t.t);
		for (auto& [key, t]: faces) SDL_DestroyTexture(t.t);
		for (auto& [key, t]: buttons) SDL_DestroyTexture(t.t);
		SDL_DestroyTexture(qr.t);
	}
	Texture Upload(const std::vector<uint8_t>& rgba, int w, int h) const {
		Texture out {SDL_CreateTexture(r, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h), static_cast<float>(w), static_cast<float>(h)};
		if (out.t == nullptr || !SDL_UpdateTexture(out.t, nullptr, rgba.data(), w * 4)) {
			SDL_DestroyTexture(out.t);
			return {};
		}
		SDL_SetTextureBlendMode(out.t, SDL_BLENDMODE_BLEND);
		return out;
	}
	[[nodiscard]] const Font* FontFor(const std::string& text) const {
		for (const auto& f: fonts) {
			if (f->Has(text)) return f.get();
		}
		return fonts.empty() ? nullptr : fonts.front().get();
	}
	[[nodiscard]] float Width(const std::string& text, float px) const {
		const Font* f = FontFor(text);
		return f != nullptr ? f->Width(text, px) : static_cast<float>(text.size()) * px * 0.6f;
	}
	// One line in a box `height` high; returns where it ends.
	float Line(const std::string& text, float x, float y, float px, float height, Color c) {
		if (text.empty()) return x;
		const Font* f = FontFor(text);
		const float w = Width(text, px);
		if (f == nullptr) {
			const float scale = px * 0.6f / SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE;
			SDL_SetRenderScale(r, scale, scale);
			SDL_SetRenderDrawColor(r, c.r, c.g, c.b, 255);
			SDL_RenderDebugText(r, x / scale, (y + (height - px * 0.6f) / 2) / scale, text.c_str());
			SDL_SetRenderScale(r, 1, 1);
			return x + w;
		}
		if (lines.size() > 64) { // (a setup's text changes for an hour)
			for (auto& [key, t]: lines) SDL_DestroyTexture(t.t);
			lines.clear();
		}
		auto [it, made] = lines.try_emplace({text, static_cast<int>(std::lround(px * 16))});
		if (made) {
			const int  tw = static_cast<int>(std::ceil(w)) + 4, th = static_cast<int>(std::ceil(height));
			const auto coverage = f->Line(text, px, tw, th);
			std::vector<uint8_t> rgba(coverage.size() * 4, 255);
			for (size_t i = 0; i < coverage.size(); i++) rgba[i * 4 + 3] = coverage[i];
			it->second = Upload(rgba, tw, th);
		}
		SDL_SetTextureColorMod(it->second.t, c.r, c.g, c.b);
		const SDL_FRect to {std::round(x), std::round(y), it->second.w, it->second.h};
		SDL_RenderTexture(r, it->second.t, nullptr, &to);
		return x + w;
	}
	[[nodiscard]] std::vector<std::string> Wrap(const std::string& text, float px, float width) const {
		std::vector<std::string> out;
		std::string              line;
		for (size_t at = 0; at < text.size();) {
			const size_t      space = std::min(text.find(' ', at), text.size());
			const std::string word  = text.substr(at, space - at), longer = line.empty() ? word : line + " " + word;
			if (!line.empty() && Width(longer, px) > width) {
				out.push_back(line);
				line = word;
			} else {
				line = longer;
			}
			at = space + 1;
		}
		if (!line.empty()) out.push_back(line);
		return out;
	}
	// The text cut to `width`, with an ellipsis; `front`: its beginning is what goes (a path).
	[[nodiscard]] std::string Fit(std::string text, float px, float width, bool front = false) const {
		if (Width(text, px) <= width) return text;
		const std::string dots = "\xe2\x80\xa6";
		while (!text.empty() && Width(front ? dots + text : text + dots, px) > width) {
			const auto inside = [](char c) { return (static_cast<uint8_t>(c) & 0xc0u) == 0x80u; };
			if (front) {
				do text.erase(0, 1);
				while (!text.empty() && inside(text.front()));
			} else {
				while (!text.empty() && inside(text.back())) text.pop_back();
				if (!text.empty()) text.pop_back();
			}
		}
		return front ? dots + text : text + dots;
	}
	const Texture& Face(const std::string& name) {
		auto [it, made] = faces.try_emplace(name);
		if (made && name.find_first_not_of("abcdefghijklmnopqrstuvwxyz") == std::string::npos) {
			const auto file = ReadFile(pictures + "/" + name + ".png");
			int        w = 0, h = 0, n = 0;
			if (uint8_t* p = file.empty() ? nullptr : stbi_load_from_memory(file.data(), static_cast<int>(file.size()), &w, &h, &n, 4); p != nullptr) {
				it->second = Upload({p, p + static_cast<size_t>(w) * static_cast<size_t>(h) * 4}, w, h);
				stbi_image_free(p);
			}
		}
		return it->second;
	}
	// A button of the pad as the Home menu draws it: a ring with a cross or a circle in it, or with `key` when that is a letter. A longer one is
	// a key of the keyboard: a frame around its name. Returns where it ends.
	float Button(bool yes, const std::string& key, float x, float y, float side, Color c) {
		const float px_text = side * 0.62f;
		if (key.size() > 1) {
			const float wide = Width(key, px_text) + side * 0.6f, thick = std::max(std::round(side * 0.07f), 1.0f);
			for (const auto& edge: {SDL_FRect {x, y, wide, thick}, {x, y + side - thick, wide, thick}, {x, y, thick, side}, {x + wide - thick, y, thick, side}}) {
				Fill(edge.x, edge.y, edge.w, edge.h, c);
			}
			Line(key, x + side * 0.3f, y, px_text, side, c);
			return x + wide;
		}
		if (!key.empty()) Line(key, x + (side - Width(key, px_text)) / 2, y, px_text, side, c);
		return Ring(!key.empty() ? Sign::None : yes ? Sign::Cross : Sign::Circle, x, y, side, c);
	}
	float Ring(Sign sign, float x, float y, float side, Color c) {
		const int px    = std::max(static_cast<int>(std::lround(side)), 8);
		auto [it, made] = buttons.try_emplace({sign, px});
		if (made) {
			std::vector<uint8_t> rgba(static_cast<size_t>(px) * static_cast<size_t>(px) * 4, 255);
			const float          s = static_cast<float>(px), half = s * 0.045f;
			for (int j = 0; j < px; j++) {
				for (int i = 0; i < px; i++) {
					const float dx = static_cast<float>(i) + 0.5f - s / 2, dy = static_cast<float>(j) + 0.5f - s / 2, d = std::hypot(dx, dy);
					// the distance to the nearest stroke: the ring, then the sign
					float       to = std::abs(d - (s / 2 - half - 0.5f));
					const float a = std::abs(dx) - s * 0.17f, b = std::abs(dy) - s * 0.17f; // (past the ends of the cross's arms)
					if (sign == Sign::Cross) {
						to = std::min(to, a > 0 && b > 0 ? std::hypot(a, b) : std::abs(std::abs(dx) - std::abs(dy)) / 1.41421f + std::max({a, b, 0.0f}));
					} else if (sign == Sign::Circle) {
						to = std::min(to, std::abs(d - s * 0.2f));
					}
					rgba[(static_cast<size_t>(j) * static_cast<size_t>(px) + static_cast<size_t>(i)) * 4 + 3] = static_cast<uint8_t>(std::lround(std::clamp(half - to + 0.5f, 0.0f, 1.0f) * 255));
				}
			}
			it->second = Upload(rgba, px, px);
		}
		SDL_SetTextureColorMod(it->second.t, c.r, c.g, c.b);
		const SDL_FRect to {std::round(x), std::round(y), it->second.w, it->second.h};
		SDL_RenderTexture(r, it->second.t, nullptr, &to);
		return x + side;
	}
	// The QR code on its white card with round corners, `side` pixels, `border` of them white around it.
	void Qr(const std::string& text, float x, float y, float side, float border, float radius) {
		const int px = static_cast<int>(std::lround(side));
		if (text != qr_text || static_cast<int>(qr.w) != px) {
			SDL_DestroyTexture(qr.t);
			qr      = {};
			qr_text = text;
			const QrCode code = MakeQrCode(text);
			const int    room = px - 2 * static_cast<int>(std::lround(border));
			if (code.size == 0 || room < code.size) return;
			const int            module = room / code.size, from = (px - module * code.size) / 2;
			std::vector<uint8_t> rgba(static_cast<size_t>(px) * static_cast<size_t>(px) * 4, 255);
			for (int j = 0; j < px; j++) {
				for (int i = 0; i < px; i++) {
					const float dx = std::max({radius - (static_cast<float>(i) + 0.5f), static_cast<float>(i) + 0.5f - (side - radius), 0.0f});
					const float dy = std::max({radius - (static_cast<float>(j) + 0.5f), static_cast<float>(j) + 0.5f - (side - radius), 0.0f});
					auto*       p  = &rgba[(static_cast<size_t>(j) * static_cast<size_t>(px) + static_cast<size_t>(i)) * 4];
					p[3]           = static_cast<uint8_t>(std::lround(std::clamp(radius - std::hypot(dx, dy) + 0.5f, 0.0f, 1.0f) * 255));
					const int mx = i - from, my = j - from;
					if (mx >= 0 && my >= 0 && mx / module < code.size && my / module < code.size && code.At(mx / module, my / module)) p[0] = p[1] = p[2] = 0;
				}
			}
			qr = Upload(rgba, px, px);
		}
		const SDL_FRect to {std::round(x), std::round(y), qr.w, qr.h};
		SDL_RenderTexture(r, qr.t, nullptr, &to);
	}
	void Fill(float x, float y, float w, float h, Color c) const {
		SDL_SetRenderDrawColor(r, c.r, c.g, c.b, 255);
		const SDL_FRect to {x, y, w, h};
		SDL_RenderFillRect(r, &to);
	}
};

NoticeScreen::NoticeScreen(SDL_Renderer* renderer, std::string assets, std::string build, std::string driver): m(std::make_unique<Impl>()) {
	m->r        = renderer;
	m->pictures = assets + "/end-screen";
	m->build    = std::move(build);
	m->driver   = std::move(driver);
	for (const char* path: kFonts) {
		if (auto f = std::make_unique<Font>(path); f->Ok()) m->fonts.push_back(std::move(f));
	}
	if (auto f = std::make_unique<Font>(assets + "/fonts/NotoSans-Regular.ttf"); f->Ok()) m->fonts.push_back(std::move(f));
}
NoticeScreen::~NoticeScreen() = default;

void NoticeScreen::Draw(const NoticeStatus& s, double seconds, NoticePrompt prompt, const NoticeKeys& keys) {
	int out_w = 0, out_h = 0;
	SDL_GetRenderOutputSize(m->r, &out_w, &out_h);
	SDL_SetRenderDrawColor(m->r, kBack.r, kBack.g, kBack.b, 255);
	SDL_RenderClear(m->r);
	// A 16:9 picture in the middle; `u`: a hundredth of its width.
	const float w = std::min(static_cast<float>(out_w), static_cast<float>(out_h) * 16 / 9), h = w * 9 / 16, u = w / 100;
	const float left = (static_cast<float>(out_w) - w) / 2 + 8 * u, right = (static_cast<float>(out_w) + w) / 2 - 8 * u;
	const float top = (static_cast<float>(out_h) - h) / 2 + h * 0.09f, bottom = (static_cast<float>(out_h) + h) / 2 - h * 0.09f;
	const bool  ended = s.state == "ended";

	// The cat, turned, in a box 20.16 u wide; its picture has 15 % more on every side.
	const float cat_w = 20.16f * u, cat_h = cat_w * 345 / 452;
	if (const Texture& face = m->Face(!ended && s.state != "failed" ? "calm" : s.face == "calm" ? "crash" : s.face); face.t != nullptr) {
		const SDL_FRect to {left - cat_w * 0.15f, top - cat_h * 0.15f, cat_w * 1.3f, cat_h * 1.3f};
		SDL_RenderTexture(m->r, face.t, nullptr, &to);
	}
	float      y         = top + cat_h + 3 * u;
	const auto paragraph = [&](const std::string& text, float px, float line, float width, Color c) {
		for (const auto& l: m->Wrap(text, px, width)) {
			m->Line(l, left, y, px, px * line, c);
			y += px * line;
		}
	};
	// The button prompts: Cross with its words, Circle with its own (NoticeKeys).
	const float words = 2.05f * u;
	const auto  buttons = [&](const std::string& cross, const std::string& circle, float row_y) {
		const float tall = 1.5f * words, icon = 2.3f * u, icon_y = row_y + (tall - icon) / 2;
		float       x    = left;
		if (!cross.empty()) x = m->Line(cross, m->Button(true, keys.yes, x, icon_y, icon, kText) + 0.8f * u, row_y, words, tall, kText) + 3 * u;
		m->Line(circle, m->Button(false, keys.no, x, icon_y, icon, kText) + 0.8f * u, row_y, words, tall, kText);
	};
	const bool asks = prompt == NoticePrompt::Question, stops = prompt == NoticePrompt::Stopping;
	paragraph(asks ? "Stop setting up DLSS?" : s.title.empty() ? "KytyPS5-Native" : s.title, 3.9f * u, 1.3f, 72.2f * u, kText);
	y += 1.2f * u;
	if (!ended) {
		paragraph(asks ? "The game starts without it. It is tried again at the next start." : stops ? "Stopping..." : s.text, words, 1.5f, 72.2f * u, kGrey);
		const float note_y = bottom - 2.56f * u;
		if (s.state == "cancelled") {
			m->Line(s.note, left, y, words, 1.5f * words, kGrey);
			return;
		}
		y += 2 * u;
		// The bar: a percentage when the setup gives one, else a block that moves (still working).
		const float bar = 60 * u, thick = 0.7f * u;
		m->Fill(left, y, bar, thick, kTrack);
		if (s.state == "failed") {
			m->Fill(left, y, bar, thick, {200, 80, 70});
		} else if (s.percent >= 0 && !stops) {
			m->Fill(left, y, bar * static_cast<float>(s.percent) / 100, thick, kBlue);
			m->Line(std::to_string(s.percent) + " %", left + bar + 1.5f * u, y + thick / 2 - 1.3f * u, 1.6f * u, 2.6f * u, kGrey);
		} else {
			const float t = static_cast<float>(std::fmod(seconds, 2.0)) / 2;
			m->Fill(left + bar * 0.8f * (t < 0.5f ? t * 2 : 2 - t * 2), y, bar * 0.2f, thick, kBlue);
		}
		if (!stops) m->Line(s.left, left, y + thick + 0.7f * u, words, 1.5f * words, kText);
		if (asks) {
			buttons("Stop", "Go on", note_y - 1.5f * words - 0.9f * u);
		} else if (prompt == NoticePrompt::Cancel) {
			buttons("", "Cancel", note_y - 1.5f * words - 0.9f * u);
		}
		if (!asks) m->Line(s.note, left, note_y, 1.6f * u, 2.56f * u, kDim);
		return;
	}
	// Bottom right the report as a QR code, bottom left the technical words, the game and the log, the last line at the bottom.
	const float card = 16.5f * u;
	m->Qr(NoticeReport(s, m->build, m->driver), right - card, bottom - card, card, u, 0.8f * u);
	const float px = 1.6f * u, line = 2.56f * u, room = right - card - 2 * u - left;
	const float tall = s.again.empty() ? 0.0f : 1.5f * words;
	paragraph(s.note, words, 1.5f, room, kGrey);
	// (two lines of the reason where they keep clear of what is above; the whole of it is in the report)
	auto reason = m->Wrap(s.text, px, room);
	if (const size_t most = bottom - 4 * line - y - tall >= 2.4f * u ? 2 : 1; reason.size() > most) {
		reason = most == 1 ? std::vector<std::string> {m->Fit(s.text, px, room)} : std::vector<std::string> {reason[0], m->Fit(reason[1] + "\xe2\x80\xa6", px, room)};
	}
	float at = bottom - static_cast<float>(reason.size() + 2) * line;
	// The button prompts, as far from the text above as from the one below.
	if (!s.again.empty()) buttons(s.again, "Back to Steam", y + std::clamp((at - y - tall) / 2, 0.0f, 1.8f * u));
	for (const auto& l: reason) {
		m->Line(l, left, at, px, line, kBlue);
		at += line;
	}
	const std::string dot   = " \xc2\xb7 ", version = m->build.substr(0, m->build.find(' '));
	std::string       rest  = (s.game.empty() ? "" : dot) + s.game_id + (s.game_version.empty() ? "" : dot + "version " + s.game_version);
	if (const std::string kyty = dot + "KytyPS5-Native " + version; m->Width(s.game, px) + m->Width(rest + kyty, px) <= room) {
		rest += kyty; // (a long name goes before it: it is in the report)
	}
	const float       after = m->Line(m->Fit(s.game, px, room - m->Width(rest, px)), left, at, px, line, kText);
	m->Line(rest, after, at, px, line, kGrey);
	m->Line(m->Fit(s.log, px, room, true), left, at + line, px, line, kDim);
}

} // namespace Libs::Graphics
