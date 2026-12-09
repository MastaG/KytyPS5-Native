#include "graphics/presentation/gameMenu.h"

#include "graphics/native_gpu/nativeShadow.h"
#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/presentation/exitVideo.h"
#include "loader/gamePatch.h"
#include "graphics/presentation/performanceOverlay.h"
#include "graphics/presentation/videoOut.h"
#include "common/emulatorConfig.h"
#include "libs/controller.h"
#include "imgui.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>

namespace Libs::Graphics {

namespace {

enum class Page : uint8_t { Closed, Main, Cheats, Upscaling, Controllers, ConfirmExit };

enum MainItem : int { ItemResume, ItemMonitoring, ItemUpscaling, ItemCheats, ItemControllers, ItemExit, MainItemCount };
// Controllers page: one row per pad, the keyboard, Back.
constexpr int kPadRowsMax = 8;
struct PadRows {
	std::array<Libs::Controller::PadEntry, kPadRowsMax> pads {};
	int                                                n = 0;
	[[nodiscard]] int Keyboard() const { return n; }
	[[nodiscard]] int Back() const { return n + 1; }
	[[nodiscard]] int Count() const { return n + 2; }
};
PadRows ReadPadRows() {
	PadRows rows;
	rows.n = Libs::Controller::PadList(rows.pads.data(), kPadRowsMax);
	return rows;
}
enum UpscalingItem : int { UpItemUpscaler, UpItemFrameGen, UpItemFlipRate, UpItemBack, UpItemCount }; // resolution/preset: per-game settings, before launch
enum ConfirmItem : int { ConfirmExitGame, ConfirmCancel, ConfirmItemCount };

struct MenuState {
	Page page     = Page::Closed;
	int  selected = 0;
};

std::mutex            g_mutex;
MenuState             g_state;
std::atomic<bool>     g_open {false};
std::atomic<uint64_t> g_revision {0};
std::string g_cheat_message;

// Window thread only: Share and Options held, for the combination.
bool g_back_down  = false;
bool g_start_down = false;

MenuState GetState() {
	std::scoped_lock lock(g_mutex);
	return g_state;
}

void SetState(MenuState state) {
	{
		std::scoped_lock lock(g_mutex);
		g_state = state;
	}
	g_open.store(state.page != Page::Closed, std::memory_order_release);
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

int ItemCount(Page page) {
    if (page == Page::Upscaling) {
        return NativeUpscaler::TitleSupported() ? static_cast<int>(UpItemCount) : 1; // Back only
    }
    if (page == Page::Cheats) {
        return static_cast<int>(Loader::GamePatch::ListCheats().size()) + 1; // Back
    }
    if (page == Page::Controllers) {
        return ReadPadRows().Count();
    }
    return page == Page::ConfirmExit ? static_cast<int>(ConfirmItemCount) :
                                      static_cast<int>(MainItemCount);
}

// The player after (step 1) or before (-1) `player` (-1: none), skipping the keyboard's own player.
int StepPlayer(int player, int step) {
    const int own = Libs::Controller::KeyboardPlayerSetting() - 1; // -1 when the keyboard is shared
    int       p   = player < 0 ? (step > 0 ? -1 : 0) : player;
    for (int i = 0; i < Config::MAX_PLAYERS; i++) {
        p = (p + step + Config::MAX_PLAYERS) % Config::MAX_PLAYERS;
        if (p != own) {
            return p;
        }
    }
    return -1;
}

// Controllers page: Cross on a pad's row makes it player 1, Left / Right moves it to another player; the pad keeps
// that player until it disconnects. Cross or Left / Right on the keyboard row moves the keyboard.
void ActivateControllers(int selected, int step) {
    const PadRows rows = ReadPadRows();
    if (selected < rows.n) {
        const auto& e      = rows.pads[static_cast<size_t>(selected)];
        const int   player = step == 0 ? 0 : StepPlayer(e.player, step);
        if (player >= 0) {
            (void)Libs::Controller::PadAssign(e.id, player);
        }
    } else if (selected == rows.Keyboard()) {
        Libs::Controller::CycleKeyboardPlayer();
    }
}

std::string CheatMessage() {
    std::scoped_lock lock(g_mutex);
    return g_cheat_message;
}
void SetCheatMessage(std::string message) {
    {
        std::scoped_lock lock(g_mutex);
        g_cheat_message = std::move(message);
    }
    g_revision.fetch_add(1, std::memory_order_acq_rel);
}

const char* MonitoringLabel(int mode) {
	switch (mode) {
		case 1: return "FPS";
		case 2: return "Compact";
		case 3: return "Detailed";
		case 4: return "Machine";
		default: return "Off";
	}
}

void StepMonitoring(int step) {
	SetPerformanceOverlayMode((PerformanceOverlayMode() + step + 5) % 5);
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

// "The game's own" flip rate chosen in the menu (or KYTY_FLIP_RATE=title at start, which is how the menu file keeps
// that choice): saved as KYTY_FLIP_RATE=title, so that a title default (the open-world title's is 1) does not come
// back at the next start. Without it a rate the menu never touched is not written, as before.
bool g_flip_rate_title = [] {
	const char* v = std::getenv("KYTY_FLIP_RATE");
	return v != nullptr && std::string(v) == "title";
}();

// The run script passes KYTY_MENU_SETTINGS (~/.config/KytyPS5-Native/menu/<title id>): the upscaler, frame
// generation and flip rate cap chosen on the Upscaling page are written there, and the next start uses them.
void SaveMenuChoice() {
	const char* path = std::getenv("KYTY_MENU_SETTINGS");
	if (path == nullptr || path[0] == '\0') {
		return;
	}
	using namespace NativeUpscaler;
	static const char* const kUpscaler[] = {"game", "hlx_fsr4", "hlx_dlss_e"};
	static_assert(std::size(kUpscaler) == static_cast<size_t>(UpscalerKind::Count));
	const auto  fg  = FrameGen();
	const char* fgs = fg == FrameGenMode::Off ? "off" : fg == FrameGenMode::Fsr3Dynamic ? "fsr3_dynamic" : "fsr3";
	std::error_code ec;
	std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
	const std::string tmp = std::string(path) + ".new";
	if (FILE* f = std::fopen(tmp.c_str(), "w")) {
		std::fprintf(f, "KYTY_UPSCALER=%s\nKYTY_FRAMEGEN=%s\n", kUpscaler[static_cast<int>(CurrentSettings().upscaler)], fgs);
		if (const int flip = VideoOut::VideoOutFlipRateOverride(); flip >= 0) {
			std::fprintf(f, "KYTY_FLIP_RATE=%d\n", flip);
		} else if (g_flip_rate_title) {
			std::fprintf(f, "KYTY_FLIP_RATE=title\n");
		}
		if (std::fclose(f) == 0) {
			std::rename(tmp.c_str(), path);
		}
	}
}

// Upscaling page: the upscaler switches live (next frame). Resolution and preset come from the game's settings in
// the launcher, because the title sizes its frame for them.
void StepUpscaling(int item, int step) {
	using namespace NativeUpscaler;
	if (item == UpItemFrameGen) { // Off <-> FSR 3 (2x), live: the next flip
		// (Dynamic uses the same memory as 2x and is not offered: development only, KYTY_FRAMEGEN=fsr3_dynamic.)
		const int n = FrameGen() == FrameGenMode::Fsr3Dynamic ? static_cast<int>(FrameGenMode::Count) : static_cast<int>(FrameGenMode::Fsr3Dynamic);
		SetFrameGen(static_cast<FrameGenMode>((static_cast<int>(FrameGen()) + (step < 0 ? n - 1 : 1)) % n));
		SaveMenuChoice();
		g_revision.fetch_add(1, std::memory_order_acq_rel);
		return;
	}
	if (item == UpItemFlipRate) { // live: the game's own -> Off (KYTY_FLIP_RATE 0, every vblank) -> On (1, every 2nd) -> ...
		// Off is 0, not the title's own rate: a title that caps itself (the open-world title asks for 1) would stay capped.
		// The game's own is offered again (issue 14: once changed, the title's rate could not be chosen any more).
		// Every 3rd vblank (2) comes only from KYTY_FLIP_RATE; stepping from it goes on as from 1.
		static constexpr int kRates[] = {-1, 0, 1};
		const int            flip     = VideoOut::VideoOutFlipRateOverride();
		const int            at       = flip < 0 ? 0 : flip == 0 ? 1 : 2;
		const int            next     = kRates[(at + (step < 0 ? 2 : 1)) % 3];
		g_flip_rate_title             = next < 0;
		VideoOut::VideoOutSetFlipRateOverride(next);
		SaveMenuChoice();
		g_revision.fetch_add(1, std::memory_order_acq_rel);
		return;
	}
	if (item != UpItemUpscaler) {
		return;
	}
	auto s     = CurrentSettings();
	const int n = static_cast<int>(UpscalerKind::Count); // Game FSR3 -> HLX FSR 4 -> HLX DLSS (Model E) -> ...
	s.upscaler  = static_cast<UpscalerKind>((static_cast<int>(s.upscaler) + (step < 0 ? n - 1 : 1)) % n);
	ApplySettings(s);
	SaveMenuChoice();
	g_revision.fetch_add(1, std::memory_order_acq_rel);
}

void LeaveGame() {
	SDL_Event quit {};
	quit.type = SDL_EVENT_QUIT;
	SDL_PushEvent(&quit);
}

void Activate(const MenuState& state) {
	if (state.page == Page::Main) {
		switch (state.selected) {
			case ItemResume: SetState({}); break;
			case ItemMonitoring: StepMonitoring(1); break;
			case ItemUpscaling: SetState({Page::Upscaling, 0}); break;
            case ItemCheats:
                SetCheatMessage("");
                SetState({Page::Cheats, 0});
                break;
			case ItemControllers: SetState({Page::Controllers, 0}); break;
			case ItemExit: SetState({Page::ConfirmExit, ConfirmExitGame}); break;
			default: break;
		}
		return;
	}
	if (state.page == Page::Controllers) {
		if (state.selected >= ReadPadRows().Back()) {
			SetState({Page::Main, ItemControllers});
		} else {
			ActivateControllers(state.selected, 0);
		}
		return;
	}
    if (state.page == Page::Upscaling) {
        if (!NativeUpscaler::TitleSupported() || state.selected == UpItemBack) {
            SetState({Page::Main, ItemUpscaling});
        } else {
            StepUpscaling(state.selected, 1);
        }
        return;
    }
    if (state.page == Page::Cheats) {
        const auto cheats = Loader::GamePatch::ListCheats();
        if (state.selected < static_cast<int>(cheats.size())) {
            const auto result = Loader::GamePatch::ToggleCheat(static_cast<size_t>(state.selected));
            SetCheatMessage(result.message);
        } else {
            SetState({Page::Main, ItemCheats});
        }
        return;
    }
	if (state.selected == ConfirmExitGame) {
		SetState({});
        MarkUserExit();
        LeaveGame();
	} else {
		SetState({Page::Main, ItemExit});
	}
}

void Back(const MenuState& state) {
    if (state.page == Page::Upscaling) {
        SetState({Page::Main, ItemUpscaling});
        return;
    }
    if (state.page == Page::Controllers) {
        SetState({Page::Main, ItemControllers});
        return;
    }
    if (state.page == Page::Cheats) {
        SetState({Page::Main, ItemCheats});
    } else {
	    SetState(state.page == Page::ConfirmExit ? MenuState {Page::Main, ItemExit} : MenuState {});
    }
}

// Navigation shared by the gamepad and the keyboard. True when the menu took the input.
bool Navigate(int up_down, int left_right, bool accept, bool back) {
	MenuState state = GetState();
	if (state.page == Page::Closed) {
		return false;
	}
	if (up_down != 0) {
		const int count = ItemCount(state.page);
		state.selected  = (state.selected + up_down + count) % count;
		SetState(state);
	} else if (left_right != 0 && state.page == Page::Main && state.selected == ItemMonitoring) {
		StepMonitoring(left_right);
	} else if (left_right != 0 && state.page == Page::Upscaling && NativeUpscaler::TitleSupported()) {
		StepUpscaling(state.selected, left_right);
	} else if (left_right != 0 && state.page == Page::Controllers) {
		ActivateControllers(state.selected, left_right);
	} else if (accept) {
		Activate(state);
	} else if (back) {
		Back(state);
	}
	return true;
}

} // namespace

bool ProcessGameMenuInput(const SDL_Event& event) {
	if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
		const bool down   = event.gbutton.down;
		const auto button = static_cast<SDL_GamepadButton>(event.gbutton.button);
		if (button == SDL_GAMEPAD_BUTTON_BACK) {
			g_back_down = down;
		} else if (button == SDL_GAMEPAD_BUTTON_START) {
			g_start_down = down;
		}
		if (!down) {
			return false; // releases go on to the game: nothing stays held there
		}
		const bool combination = (button == SDL_GAMEPAD_BUTTON_BACK && g_start_down) ||
		                         (button == SDL_GAMEPAD_BUTTON_START && g_back_down);
		if (button == SDL_GAMEPAD_BUTTON_GUIDE || combination) {
			SetState(GameMenuOpen() ? MenuState {} : MenuState {Page::Main, ItemResume});
			return true;
		}
		switch (button) {
			case SDL_GAMEPAD_BUTTON_DPAD_UP: return Navigate(-1, 0, false, false);
			case SDL_GAMEPAD_BUTTON_DPAD_DOWN: return Navigate(1, 0, false, false);
			case SDL_GAMEPAD_BUTTON_DPAD_LEFT: return Navigate(0, -1, false, false);
			case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: return Navigate(0, 1, false, false);
			case SDL_GAMEPAD_BUTTON_SOUTH: return Navigate(0, 0, true, false);
			case SDL_GAMEPAD_BUTTON_EAST: return Navigate(0, 0, false, true);
			default: return GameMenuOpen();
		}
	}
	if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
		return GameMenuOpen();
	}
	// A key the menu took on its way down is the menu's on its way up too: the game must not see a lone release
	// (Yotei opened its own pause menu from the Enter/arrow releases of a menu session).
	static std::array<bool, SDL_SCANCODE_COUNT> taken {};
	if (event.type == SDL_EVENT_KEY_UP && event.key.scancode < SDL_SCANCODE_COUNT && taken[event.key.scancode]) {
		taken[event.key.scancode] = false;
		return true;
	}
	if (event.type == SDL_EVENT_KEY_DOWN && event.key.scancode < SDL_SCANCODE_COUNT &&
	    (event.key.key == SDLK_F10 || GameMenuOpen())) {
		taken[event.key.scancode] = true;
	}
	if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_F10) {
		if (!event.key.repeat) {
			SetState(GameMenuOpen() ? MenuState {} : MenuState {Page::Main, ItemResume});
		}
		return true;
	}
	if (event.type == SDL_EVENT_KEY_DOWN && GameMenuOpen()) {
		switch (event.key.key) {
			case SDLK_UP: return Navigate(-1, 0, false, false);
			case SDLK_DOWN: return Navigate(1, 0, false, false);
			case SDLK_LEFT: return Navigate(0, -1, false, false);
			case SDLK_RIGHT: return Navigate(0, 1, false, false);
			case SDLK_RETURN:
			case SDLK_KP_ENTER: return Navigate(0, 0, true, false);
			case SDLK_ESCAPE:
			case SDLK_BACKSPACE: return Navigate(0, 0, false, true);
			default: return true;
		}
	}
	return false;
}

bool GameMenuOpen() noexcept {
	return g_open.load(std::memory_order_acquire);
}

uint64_t GameMenuRevision() noexcept {
	return g_revision.load(std::memory_order_acquire) + Libs::Controller::PadRouterRevision();
}

void DrawGameMenu(vk::Extent2D extent) {
	const MenuState state = GetState();
	if (state.page == Page::Closed) {
		return;
	}
	const ImVec2 display(static_cast<float>(extent.width), static_cast<float>(extent.height));
	const float  scale = std::max(std::min(display.x / 1280.0f, display.y / 720.0f), 0.5f);
	ImGui::GetBackgroundDrawList()->AddRectFilled({0.0f, 0.0f}, display, IM_COL32(0, 0, 0, 170));
	ImGui::SetNextWindowPos({display.x * 0.5f, display.y * 0.5f}, ImGuiCond_Always, {0.5f, 0.5f});
    constexpr const char* hint = "Cross / Enter: select    Circle / Esc: back    PS / F10: close";
    ImGui::PushFont(nullptr, 17.0f * scale);
    const float hint_width = ImGui::CalcTextSize(hint).x + 2.0f * 24.0f * scale;
    ImGui::PopFont();
    ImGui::SetNextWindowSize(
        {std::max(std::min(std::max(460.0f * scale, hint_width), display.x - 32.0f), 1.0f), 0.0f},
        ImGuiCond_Always);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {24.0f * scale, 22.0f * scale});
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {12.0f * scale, 12.0f * scale});
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 10.0f * scale);
	ImGui::PushFont(nullptr, 22.0f * scale);
	constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
	                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize |
	                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
	ImGui::Begin("##KytyGameMenu", nullptr, flags);
	ImGui::TextUnformatted("KytyPS5-Native");
	ImGui::SameLine();
	ImGui::TextDisabled("%s", NativeGpu::PrimaryRendering() ? "native PS5 GPU path" : "Vulkan path");
	ImGui::Separator();
	float       row_height = 44.0f * scale; // the patch list uses smaller rows
	// A label longer than the room left of its value is cut and ends in "...".
	const auto fit = [](const char* text, float room) {
		std::string s(text);
		if (ImGui::CalcTextSize(s.c_str()).x <= room) {
			return s;
		}
		while (!s.empty() && ImGui::CalcTextSize((s + "...").c_str()).x > room) {
			s.pop_back();
			while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0u) == 0x80u) {
				s.pop_back(); // no half UTF-8 character
			}
		}
		return s + "...";
	};
	// `detail`: a second, smaller line under the label (the Controllers page); the row grows for it.
	auto row = [&](int index, const char* label, const char* value, const char* detail = nullptr) {
        const bool   selected = state.selected == index;
        const ImVec2 start    = ImGui::GetCursorScreenPos();
        const float  width    = ImGui::GetContentRegionAvail().x;
        const float  pad      = 12.0f * scale;
        const float  detail_size = 16.0f * scale;
        const float  height   = detail != nullptr ? row_height + detail_size : row_height;
        auto*        draw     = ImGui::GetWindowDrawList();
        if (selected) {
            draw->AddRectFilled(start, {start.x + width, start.y + height}, IM_COL32(255, 255, 255, 40), 6.0f * scale);
        }
        const float value_width = value != nullptr ? ImGui::CalcTextSize(value).x : 0.0f;
        const float room        = width - value_width - (value != nullptr ? 3.0f : 2.0f) * pad;
        const float line        = ImGui::GetTextLineHeight();
        const float label_y     = start.y + (height - line - (detail != nullptr ? detail_size : 0.0f)) * 0.5f;
        draw->AddText({start.x + pad, label_y}, IM_COL32(240, 240, 245, 255), fit(label, room).c_str());
        if (detail != nullptr) {
            draw->AddText(ImGui::GetFont(), detail_size, {start.x + pad, label_y + line}, IM_COL32(150, 150, 160, 255),
                          detail);
        }
        if (value != nullptr) {
            draw->AddText({start.x + width - value_width - pad, start.y + (height - line) * 0.5f},
                          IM_COL32(170, 200, 255, 255), value);
        }
        ImGui::Dummy({width, height});
	};
	if (state.page == Page::Main) {
		row(ItemResume, "Resume", nullptr);
		row(ItemMonitoring, "Monitoring", MonitoringLabel(PerformanceOverlayMode()));
		row(ItemUpscaling, "Upscaling", NativeUpscaler::TitleSupported()
		                                    ? NativeUpscaler::UpscalerName(NativeUpscaler::CurrentSettings().upscaler)
		                                    : "n/a");
        row(ItemCheats, "Cheats / Patches", nullptr);
		{
			char pads[32];
			std::snprintf(pads, sizeof(pads), "%d connected", Libs::Controller::PadList(nullptr, 0));
			row(ItemControllers, "Controllers", pads);
		}
		row(ItemExit, "Exit game", nullptr);
    } else if (state.page == Page::Upscaling) {
        using namespace NativeUpscaler;
        ImGui::TextUnformatted("Upscaling");
        if (!TitleSupported()) {
            ImGui::PushFont(nullptr, 16.0f * scale);
            ImGui::TextWrapped("%s", Status().c_str());
            ImGui::PopFont();
            row(0, "Back", nullptr);
        } else {
            const auto s      = CurrentSettings();
            const int  level  = s.preset == Preset::Custom ? s.level : PresetLevel(s.preset);
            const auto size   = LevelSize(level);
            const auto output = OutputSize();
            const auto target = TargetSize();
            char       ratio[160];
            const std::string up = std::string("< ") + UpscalerName(s.upscaler) + " >";
            row(UpItemUpscaler, "Upscaler", up.c_str());
            const std::string fg = std::string("< ") + FrameGenName(FrameGen()) + " >";
            row(UpItemFrameGen, "Frame generation", fg.c_str());
            const int         flip  = VideoOut::VideoOutFlipRateOverride();
            const int         own   = VideoOut::VideoOutTitleFlipRate();
            const std::string flips = flip < 0   ? std::string("< The game's own") +
                                                     (own == 0   ? " (every vblank) >" :
                                                      own == 1   ? " (every 2nd vblank) >" :
                                                      own == 2   ? " (every 3rd vblank) >" : " >") :
                                      flip == 0 ? std::string("< Off (every vblank) >") :
                                      flip == 1 ? std::string("< On (every 2nd vblank) >") :
                                                  std::string("< On (every 3rd vblank) >");
            row(UpItemFlipRate, "Flip rate cap", flips.c_str());
            row(UpItemBack, "Back", nullptr);
            ImGui::Separator();
            ImGui::PushFont(nullptr, 16.0f * scale);
            if (level >= 0 && size.first != 0 && target.first != 0 && target.first != output.first) {
                std::snprintf(ratio, sizeof(ratio), "%s: %u x %u -> %u x %u (%.2fx), scaled to %u x %u", PresetName(s.preset), size.first,
                              size.second, target.first, target.second, static_cast<double>(target.first) / size.first, output.first,
                              output.second);
            } else if (level >= 0 && size.first != 0) {
                std::snprintf(ratio, sizeof(ratio), "%s: %u x %u -> %u x %u (%.2fx)", PresetName(s.preset), size.first, size.second,
                              output.first, output.second, static_cast<double>(output.first) / size.first);
            } else {
                std::snprintf(ratio, sizeof(ratio), "%s: resolution chosen by the game -> %u x %u", PresetName(s.preset), output.first,
                              output.second);
            }
            ImGui::TextUnformatted(ratio);
            ImGui::TextWrapped("%s", Status().c_str());
            if (const std::string fg_status = FrameGenStatus(); !fg_status.empty()) {
                ImGui::TextWrapped("%s", fg_status.c_str());
            } else if (FrameGen() == FrameGenMode::Fsr3) {
                ImGui::TextWrapped("Frame generation: one interpolated frame between real frames (FSR 3.1); the game runs at half the refresh rate.");
            } else if (FrameGen() == FrameGenMode::Fsr3Dynamic) {
                ImGui::TextWrapped("Frame generation: interpolated frames (FSR 3.1) only for the refreshes the game misses; none at 60 FPS.");
            }
            if (level > 15) {
                ImGui::TextWrapped("Below 1920 x 1080 (the game's lowest built-in level) is experimental.");
            }
            if (s.output_h != 0 && s.upscaler == UpscalerKind::Game) {
                ImGui::TextWrapped("Output %dp applies to HLX; the game's FSR3 always outputs at the game's resolution.", s.output_h);
            } else if (s.output_h != 0 && level < 0) {
                ImGui::TextWrapped("Output %dp needs a fixed preset; with the game's dynamic resolution HLX outputs at the game's resolution.",
                                   s.output_h);
            }
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.72f, 0.28f, 1.0f)); // amber
            if (const int restart = RenderSizeRestart(); restart == 1) {
                ImGui::TextWrapped("Restart the game for its native resolution: it was started with HLX's %s preset and keeps that "
                                   "render resolution until it restarts (this choice is kept for the next start).",
                                   PresetName(s.preset));
            } else if (restart == 2) {
                ImGui::TextWrapped("Restart the game for the %s preset's render resolution: it was started with its own upscaler and "
                                   "renders at its native resolution until it restarts (this choice is kept for the next start).",
                                   PresetName(s.preset));
            }
            ImGui::TextWrapped("Warning: changing the upscaler during play restarts it and can crash the system on the BC-250 when memory is "
                               "tight (with frame generation in particular). Choose it in the launcher before starting the game.");
            ImGui::PopStyleColor();
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            ImGui::TextWrapped("Left / Right: switch upscaler (next frame; the render resolution at the next start). Preset and output "
                               "resolution: game settings in the launcher.");
            ImGui::PopStyleColor();
            ImGui::PopFont();
        }
    } else if (state.page == Page::Cheats) {
        ImGui::TextUnformatted("Cheats / Patches");
        const auto cheats = Loader::GamePatch::ListCheats();
        if (cheats.empty())
            ImGui::TextDisabled("%s", Loader::GamePatch::CheatStatus().c_str());
        // A patch file can hold more patches than fit on the screen (28 in one we use): only the rows that fit are
        // drawn, the window follows the selection, and a bar on the right shows where it is in the list.
        const int   total   = static_cast<int>(cheats.size()) + 1; // the patches and Back
        row_height          = 34.0f * scale;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {12.0f * scale, 4.0f * scale});
        ImGui::PushFont(nullptr, 19.0f * scale);
        const float spacing = 4.0f * scale;
        const float fixed   = 290.0f * scale;                       // title, header, hint lines, the note, padding
        const int   fit     = std::max(3, static_cast<int>((display.y * 0.92f - fixed) / (row_height + spacing)));
        const int   shown   = std::min(total, fit);
        static int  first   = 0;
        if (state.selected < first) first = state.selected;
        if (state.selected >= first + shown) first = state.selected - shown + 1;
        first = std::clamp(first, 0, total - shown);
        ImGui::PushFont(nullptr, 16.0f * scale);
        if (first > 0)
            ImGui::TextDisabled("^ %d more above", first);
        ImGui::PopFont();
        const float list_top = ImGui::GetCursorScreenPos().y;
        for (int index = first; index < first + shown; ++index) {
            if (index == total - 1) {
                row(index, "Back", nullptr);
                continue;
            }
            const auto& c = cheats[static_cast<size_t>(index)];
            // Applied is what is running; enabled is saved for the next launch.
            std::string value;
            if (c.applied != c.enabled) {
                value = c.enabled ? "ON (next)" : "OFF (next)";
            } else if (c.live) {
                value = c.enabled ? "ON  LIVE" : "OFF LIVE";
            } else {
                value = c.applied ? "ON  ACTIVE" : "OFF";
            }
            row(index, c.name.c_str(), value.c_str());
        }
        const float list_bottom = ImGui::GetCursorScreenPos().y - spacing;
        if (shown < total) {
            // the scroll bar, in the window's right padding
            const float x     = ImGui::GetWindowPos().x + ImGui::GetWindowSize().x - 12.0f * scale;
            const float track = list_bottom - list_top;
            const float thumb = std::max(track * static_cast<float>(shown) / static_cast<float>(total), 12.0f * scale);
            const float y     = list_top + (track - thumb) * static_cast<float>(first) / static_cast<float>(total - shown);
            auto*       draw  = ImGui::GetWindowDrawList();
            draw->AddRectFilled({x - 2.0f * scale, list_top}, {x + 2.0f * scale, list_bottom}, IM_COL32(255, 255, 255, 30),
                                2.0f * scale);
            draw->AddRectFilled({x - 3.0f * scale, y}, {x + 3.0f * scale, y + thumb}, IM_COL32(170, 200, 255, 200), 3.0f * scale);
        }
        ImGui::PushFont(nullptr, 16.0f * scale);
        if (first + shown < total)
            ImGui::TextDisabled("v %d more below", total - first - shown);
        ImGui::PopFont();
        ImGui::PopFont();
        ImGui::PopStyleVar();
        ImGui::Separator();
        ImGui::PushFont(nullptr, 16.0f * scale);
        const auto message = CheatMessage();
        if (!message.empty())
            ImGui::TextWrapped("%s", message.c_str());
        else
            ImGui::TextWrapped("LIVE: safe one-byte patch only. Code hooks require game restart.");
        ImGui::PopFont();
	} else if (state.page == Page::Controllers) {
		ImGui::TextUnformatted("Controllers");
		const PadRows rows     = ReadPadRows();
		const int     keyboard = Libs::Controller::KeyboardPlayerSetting();
		for (int i = 0; i < rows.n; i++) {
			const auto& e = rows.pads[static_cast<size_t>(i)];
			char        detail[32];
			char        value[24];
			if (e.battery >= 0) {
				std::snprintf(detail, sizeof(detail), "%s, %d%%", e.wireless ? "Wireless" : "USB", e.battery);
			} else {
				std::snprintf(detail, sizeof(detail), "%s", e.wireless ? "Wireless" : "USB");
			}
			if (e.player >= 0) {
				std::snprintf(value, sizeof(value), "< Player %d >", e.player + 1);
			} else {
				std::snprintf(value, sizeof(value), "< None >");
			}
			row(i, e.name, value, detail);
		}
		char kb[48];
		if (keyboard == 0) {
			std::snprintf(kb, sizeof(kb), "< Shared with player 1 >");
		} else {
			std::snprintf(kb, sizeof(kb), "< Player %d >", keyboard);
		}
		row(rows.Keyboard(), "Keyboard", kb);
		row(rows.Back(), "Back", nullptr);
	} else {
		ImGui::TextUnformatted("Exit the game?");
		ImGui::TextDisabled("Progress the game has not saved is lost.");
		row(ConfirmExitGame, "Exit game", nullptr);
		row(ConfirmCancel, "Cancel", nullptr);
	}
	ImGui::Separator();
	ImGui::PushFont(nullptr, 17.0f * scale);
	ImGui::TextDisabled("Cross / Enter: select    Circle / Esc: back    PS / F10: close");
	ImGui::PopFont();
	ImGui::End();
	ImGui::PopFont();
	ImGui::PopStyleVar(3);
}

} // namespace Libs::Graphics
