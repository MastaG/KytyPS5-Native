#ifndef EMULATOR_SRC_GRAPHICS_PRESENTATION_PERFORMANCEOVERLAY_H_
#define EMULATOR_SRC_GRAPHICS_PRESENTATION_PERFORMANCEOVERLAY_H_

#include "graphics/host_gpu/vulkanCommon.h"
#include "graphics/presentation/overlayRules.h"

#include <cstdint>
#include <optional>

namespace Libs::Graphics {

struct GraphicContext;

// Called for each main-bus guest flip, with the guest's video-out size.
void PerformanceOverlayRecordFlip(uint32_t guest_width, uint32_t guest_height) noexcept;
// Every image presented to the display, generated frames included (the overlay shows their rate next to the
// game's with frame generation on). `at`: when, by Picture::MonoSec. `picture`: nothing for one that is only shown again. Any thread.
void PerformanceOverlayRecordPresent(double at, std::optional<OverlayRules::PictureKind> picture, bool hdr) noexcept;
// The generated picture recorded last was finished by the GPU at `at`: it was given to the display before that.
void PerformanceOverlayRecordFinished(double at) noexcept;

[[nodiscard]] bool PerformanceOverlayEnabled() noexcept;
void               TogglePerformanceOverlay() noexcept;
// Switches between the compact and the detailed panel, showing the panel if it was hidden.
void TogglePerformanceOverlayDetails() noexcept;

// 0 hidden, 1 FPS and the graph, 2 compact, 3 detailed, 4 the machine: cores, temperatures, GPU
// (the game menu's monitoring switch).
// Of the new one (overlayLive.h): OverlayRules::Level.
[[nodiscard]] int PerformanceOverlayMode() noexcept;
[[nodiscard]] int PerformanceOverlayModes() noexcept; // how many there are, with 0
void              SetPerformanceOverlayMode(int mode) noexcept;
// How large the new one is drawn, in percent: one of OverlayRules::SCALES.
[[nodiscard]] int PerformanceOverlayScale() noexcept;
void              SetPerformanceOverlayScale(int percent) noexcept;
// While an app in a headset is connected, the level and the scale are the headset's, as is what is chosen then; when it goes, the display has its own back. One that was never chosen there is as on the
// display, and that is so again after AsOnTv.
[[nodiscard]] bool PerformanceOverlayInHeadset() noexcept;
void               PerformanceOverlayLevelAsOnTv();
void               PerformanceOverlayScaleAsOnTv() noexcept;
// The new overlay: its level, or that it is off, is kept for every game and the next start (menuEveryGame.h), unless
// this game has a level of its own. The F2 keys do it themselves.
void                                 KeepPerformanceOverlay();
[[nodiscard]] OverlayRules::Position PerformanceOverlayPosition() noexcept; // ... and where
void                                 SetPerformanceOverlayPosition(OverlayRules::Position position) noexcept;
// The same in a headset, which has a position of its own. Nothing: the player has chosen none, and it is where the TV has it.
// `hands`: the title has opened the VR controllers' ports. For one that has not they are a pad: no overlay hangs at a hand or a sleeve, and where one was chosen such titles have a corner of their own.
[[nodiscard]] std::optional<OverlayRules::Position> PerformanceOverlayVrPosition(bool hands = true) noexcept;
void                                 SetPerformanceOverlayVrPosition(std::optional<OverlayRules::Position> position, bool hands = true) noexcept;
// Once, before the first picture: what the player chose for every game (KYTY_OVERLAY_LEVEL, KYTY_OVERLAY_SCALE, KYTY_OVERLAY_POSITION, KYTY_OVERLAY_POSITION_VR, KYTY_OVERLAY_LEVEL_VR, KYTY_OVERLAY_SCALE_VR), for the new overlay.
void StartPerformanceOverlay() noexcept;

// Changes when the panel needs a repaint without a guest flip (toggled, or the guest stalled).
[[nodiscard]] uint64_t PerformanceOverlayRevision() noexcept;
void                   PerformanceOverlayRepaint() noexcept;

// Must run between ImGui::NewFrame() and ImGui::Render(), on the present thread while the
// graphics subsystem is alive. Draws in the top-right corner, the new one in the corner or side that is chosen. Its lower right corner, or 0 when hidden or at the bottom.
struct PerformanceOverlayEdges {
	float right = 0, bottom = 0;
	// Below what something beside it with its left edge at `left` has to stay.
	[[nodiscard]] float Above(float left) const { return right > left ? bottom : 0; }
};
PerformanceOverlayEdges DrawPerformanceOverlay(const GraphicContext& graphics, vk::Extent2D extent);

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_PRESENTATION_PERFORMANCEOVERLAY_H_
