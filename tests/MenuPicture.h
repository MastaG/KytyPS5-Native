#ifndef KYTY_TESTS_MENUPICTURE_H_
#define KYTY_TESTS_MENUPICTURE_H_

#include "imgui.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// ImGui's frame as a picture, drawn by the processor: for looking at a page without a graphics card, and for asking what is where. For a context with
// ImGuiBackendFlags_RendererHasTextures, after ImGui::Render().
class MenuPicture {
public:
	int                   width = 0, height = 0;
	std::vector<uint32_t> pixels; // IM_COL32

	MenuPicture(int w, int h, uint32_t ground): width(w), height(h), pixels(static_cast<size_t>(w) * static_cast<size_t>(h), ground) {
		const auto* data = ImGui::GetDrawData();
		if (data->Textures != nullptr) {
			for (auto* t: *data->Textures) {
				if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates) {
					t->SetTexID(reinterpret_cast<ImTextureID>(t)); // (read where it is, at each triangle)
					t->SetStatus(ImTextureStatus_OK);
				} else if (t->Status == ImTextureStatus_WantDestroy) {
					t->SetTexID(ImTextureID_Invalid);
					t->SetStatus(ImTextureStatus_Destroyed);
				}
			}
		}
		for (const auto* list: data->CmdLists) {
			for (const auto& c: list->CmdBuffer) {
				const auto* texture = reinterpret_cast<const ImTextureData*>(c.GetTexID());
				for (unsigned i = 0; i + 2 < c.ElemCount; i += 3) {
					const auto at = [&](unsigned k) -> const ImDrawVert& { return list->VtxBuffer[static_cast<int>(c.VtxOffset + list->IdxBuffer[static_cast<int>(c.IdxOffset + i + k)])]; };
					Triangle(at(0), at(1), at(2), c.ClipRect, texture);
				}
			}
		}
	}
	[[nodiscard]] uint32_t At(float x, float y) const { return pixels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)]; }
	bool                   Save(const std::string& file) {
        SDL_Surface* s  = SDL_CreateSurfaceFrom(width, height, SDL_PIXELFORMAT_RGBA32, pixels.data(), width * 4);
        const bool   ok = s != nullptr && SDL_SaveBMP(s, file.c_str());
        SDL_DestroySurface(s);
        return ok;
	}

private:
	void Triangle(const ImDrawVert& a, const ImDrawVert& b, const ImDrawVert& c, const ImVec4& clip, const ImTextureData* texture) {
		const float area = (b.pos.x - a.pos.x) * (c.pos.y - a.pos.y) - (b.pos.y - a.pos.y) * (c.pos.x - a.pos.x);
		if (area == 0.0f || texture == nullptr) {
			return;
		}
		const int x0 = std::max({0, static_cast<int>(clip.x), static_cast<int>(std::min({a.pos.x, b.pos.x, c.pos.x}))}), x1 = std::min({width, static_cast<int>(clip.z), static_cast<int>(std::max({a.pos.x, b.pos.x, c.pos.x})) + 1});
		const int y0 = std::max({0, static_cast<int>(clip.y), static_cast<int>(std::min({a.pos.y, b.pos.y, c.pos.y}))}), y1 = std::min({height, static_cast<int>(clip.w), static_cast<int>(std::max({a.pos.y, b.pos.y, c.pos.y})) + 1});
		const auto edge   = [&](const ImVec2& p, const ImVec2& q, float px, float py) { return ((q.x - p.x) * (py - p.y) - (q.y - p.y) * (px - p.x)) / area; };
		const auto counts = [&](float w, const ImVec2& p, const ImVec2& q) { // on the edge of two triangles: for one of them
			const float dx = (q.x - p.x) * (area > 0 ? 1.0f : -1.0f), dy = (q.y - p.y) * (area > 0 ? 1.0f : -1.0f);
			return w > 0.0f || (w == 0.0f && (dy < 0.0f || (dy == 0.0f && dx > 0.0f)));
		};
		const auto same = [](const ImDrawVert& p, const ImDrawVert& q) { return p.uv.x == q.uv.x && p.uv.y == q.uv.y && p.col == q.col; };
		const bool flat = same(a, b) && same(a, c); // one colour all over: its texel is read once
		float      one[4] {}, flat_alpha = 0, flat_from[3] {};
		if (flat) {
			Texel(texture, a.uv.x, a.uv.y, one);
			flat_alpha = one[3] * static_cast<float>(a.col >> 24u) / 255.0f;
			for (unsigned k = 0; k < 3; k++) flat_from[k] = one[k] * static_cast<float>(a.col >> (8 * k) & 255u);
		}
		uint32_t last_to = 0, last_out = 0;
		bool     has_last = false;
		for (int y = y0; y < y1; y++) {
			const float py     = static_cast<float>(y) + 0.5f;
			// Each edge has its pixels of a row on one side: what all three have is one stretch.
			int from_x = x0, to_x = x1;
			const auto cut = [&](const ImVec2& p, const ImVec2& q) {
				const auto has = [&](int x) { return counts(edge(p, q, static_cast<float>(x) + 0.5f, py), p, q); };
				if (from_x >= to_x) return;
				const bool first = has(from_x), last = has(to_x - 1);
				if (first && last) return;
				if (!first && !last) { to_x = from_x; return; }
				int lo = from_x, hi = to_x - 1; // has(lo) == first, has(hi) == last
				while (hi - lo > 1) (has(lo + (hi - lo) / 2) == first ? lo : hi) = lo + (hi - lo) / 2;
				(first ? to_x : from_x) = hi;
			};
			cut(b.pos, c.pos), cut(c.pos, a.pos), cut(a.pos, b.pos);
			auto* row = pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(width);
			for (int x = from_x; x < to_x; x++) {
				auto& to = row[x];
				if (flat) {
					if (!has_last || to != last_to) {
						uint32_t out = 0xff000000u;
						for (unsigned k = 0; k < 24; k += 8) {
							out |= static_cast<uint32_t>(std::lround(std::clamp(flat_from[k / 8] * flat_alpha + static_cast<float>(to >> k & 255u) * (1.0f - flat_alpha), 0.0f, 255.0f))) << k;
						}
						last_to = to, last_out = out, has_last = true;
					}
					to = last_out;
					continue;
				}
				const float px = static_cast<float>(x) + 0.5f;
				const float wa = edge(b.pos, c.pos, px, py), wb = edge(c.pos, a.pos, px, py), wc = edge(a.pos, b.pos, px, py);
				const auto mix = [&](auto of) { return wa * of(a) + wb * of(b) + wc * of(c); };
				float      texel[4];
				Texel(texture, mix([](const ImDrawVert& v) { return v.uv.x; }), mix([](const ImDrawVert& v) { return v.uv.y; }), texel);
				const float alpha = texel[3] * mix([](const ImDrawVert& v) { return static_cast<float>(v.col >> 24u); }) / 255.0f;
				uint32_t    out   = 0xff000000u;
				for (unsigned k = 0; k < 24; k += 8) {
					const float from = texel[k / 8] * mix([k](const ImDrawVert& v) { return static_cast<float>(v.col >> k & 255u); });
					out |= static_cast<uint32_t>(std::lround(std::clamp(from * alpha + static_cast<float>(to >> k & 255u) * (1.0f - alpha), 0.0f, 255.0f))) << k;
				}
				to = out;
			}
		}
	}
	static void Texel(const ImTextureData* t, float u, float v, float (&out)[4]) {
		const float x = u * static_cast<float>(t->Width) - 0.5f, y = v * static_cast<float>(t->Height) - 0.5f;
		const float fx = x - std::floor(x), fy = y - std::floor(y);
		std::fill(std::begin(out), std::end(out), 0.0f);
		for (int i = 0; i < 4; i++) {
			const int   tx = std::clamp(static_cast<int>(std::floor(x)) + i % 2, 0, t->Width - 1), ty = std::clamp(static_cast<int>(std::floor(y)) + i / 2, 0, t->Height - 1);
			const float w     = (i % 2 == 0 ? 1.0f - fx : fx) * (i / 2 == 0 ? 1.0f - fy : fy);
			const auto* p     = t->Pixels + (static_cast<size_t>(ty) * static_cast<size_t>(t->Width) + static_cast<size_t>(tx)) * static_cast<size_t>(t->BytesPerPixel);
			const bool  whole = t->BytesPerPixel == 4;
			for (int k = 0; k < 4; k++) {
				out[k] += w * (whole ? static_cast<float>(p[k]) / 255.0f : k == 3 ? static_cast<float>(p[0]) / 255.0f : 1.0f);
			}
		}
	}
};

#endif // KYTY_TESTS_MENUPICTURE_H_
