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
		for (int y = y0; y < y1; y++) {
			for (int x = x0; x < x1; x++) {
				const float px = static_cast<float>(x) + 0.5f, py = static_cast<float>(y) + 0.5f;
				const auto  edge = [&](const ImVec2& p, const ImVec2& q) { return ((q.x - p.x) * (py - p.y) - (q.y - p.y) * (px - p.x)) / area; };
				const auto  counts = [&](float w, const ImVec2& p, const ImVec2& q) { // on the edge of two triangles: for one of them
					const float dx = (q.x - p.x) * (area > 0 ? 1.0f : -1.0f), dy = (q.y - p.y) * (area > 0 ? 1.0f : -1.0f);
					return w > 0.0f || (w == 0.0f && (dy < 0.0f || (dy == 0.0f && dx > 0.0f)));
				};
				const float wa = edge(b.pos, c.pos), wb = edge(c.pos, a.pos), wc = edge(a.pos, b.pos);
				if (!counts(wa, b.pos, c.pos) || !counts(wb, c.pos, a.pos) || !counts(wc, a.pos, b.pos)) {
					continue;
				}
				const auto mix = [&](auto of) { return wa * of(a) + wb * of(b) + wc * of(c); };
				float      texel[4];
				Texel(texture, mix([](const ImDrawVert& v) { return v.uv.x; }), mix([](const ImDrawVert& v) { return v.uv.y; }), texel);
				auto&       to    = pixels[static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)];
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
