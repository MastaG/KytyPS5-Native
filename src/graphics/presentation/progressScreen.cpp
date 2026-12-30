#include "graphics/presentation/progressScreen.h"

#include "graphics/presentation/exitVideo.h"
#include "graphics/presentation/link/setupThere.h"
#include "graphics/presentation/noticeScreen.h"
#include "graphics/presentation/setupPrompt.h"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vulkan/vulkan_core.h>

const char* KytyBuildInfo(); // (gameMenu.cpp, buildTime.cpp)

namespace Libs::Graphics {

namespace {

constexpr int kNoticeStartAgain = 10; // (kytyps5-run.sh, end_notice)

// "0.3.0 83995dc" from the Home menu's build line "v0.3.0 (dot) 83995dc (dot) built ...".
std::string ShortBuild() {
	const std::string dot = " \xc2\xb7 ";
	std::string       all = KytyBuildInfo();
	const size_t      v   = all.rfind('v', all.find(dot + "built "));
	if (v == std::string::npos) return "";
	all                 = all.substr(v + 1);
	const size_t first  = all.find(dot);
	const size_t second = first == std::string::npos ? first : all.find(dot, first + dot.size());
	return first == std::string::npos ? all : all.substr(0, first) + " " + all.substr(first + dot.size(), second == std::string::npos ? second : second - first - dot.size());
}

// The Vulkan driver behind the window ("radv Mesa 26.3.2"), "" with another renderer.
std::string DriverName(SDL_Renderer* renderer) {
	const auto props    = SDL_GetRendererProperties(renderer);
	auto*      instance = static_cast<VkInstance>(SDL_GetPointerProperty(props, SDL_PROP_RENDERER_VULKAN_INSTANCE_POINTER, nullptr));
	auto*      device   = static_cast<VkPhysicalDevice>(SDL_GetPointerProperty(props, SDL_PROP_RENDERER_VULKAN_PHYSICAL_DEVICE_POINTER, nullptr));
	const auto load     = reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
	if (instance == nullptr || device == nullptr || load == nullptr) return "";
	const auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(load(instance, "vkGetPhysicalDeviceProperties2"));
	if (get == nullptr) return "";
	VkPhysicalDeviceDriverProperties driver {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
	VkPhysicalDeviceProperties2      all {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
	get(device, &all);
	return std::string(driver.driverName) + " " + driver.driverInfo;
}

// The names of the buttons in the places of Cross and Circle, on this pad. The Home menu's row for them counts here too (KYTY_PAD_GLYPHS).
NoticeKeys KeysOf(SDL_JoystickID pad) {
	const char*            v     = std::getenv("KYTY_PAD_GLYPHS");
	const std::string_view asked = v != nullptr ? v : "";
	const auto             south = SDL_GetGamepadButtonLabel(SDL_GetGamepadFromID(pad), SDL_GAMEPAD_BUTTON_SOUTH);
	const bool             any   = asked != "ps" && asked != "xbox" && asked != "steam" && asked != "switch";
	if (asked == "xbox" || asked == "steam" || (any && south == SDL_GAMEPAD_BUTTON_LABEL_A)) return {"A", "B"};
	if (asked == "switch" || (any && south == SDL_GAMEPAD_BUTTON_LABEL_B)) return {"B", "A"};
	return {};
}
bool HasPad() {
	int             n    = 0;
	SDL_JoystickID* pads = SDL_GetGamepads(&n);
	SDL_free(pads);
	return n > 0;
}

} // namespace

// A full-screen window that shows a one-time setup's progress before a game, so nobody looks at a black screen: the
// launch wrapper writes the status file (NoticeStatus). It closes on done, a few seconds after failed (the game starts either
// way) or cancelled, when the file goes away, or when the wrapper ends.
// While a setup runs, Circle asks whether to stop it and Cross then does (setupPrompt.h): the file <status file>.stop tells the wrapper,
// which ends the setup. Its last word is cancelled. To KytyLink's service it is the title that loads (setupThere.h, KYTY_SETUP_TITLE); one that is closed from
// there ends the wrapper, and with it the setup.
// state=ended is the reason a title ended for (NativeGpu::WriteEndNotice, or the wrapper's end_reason after a crash): it stays
// for 60 seconds, long enough for a photo of its QR code. Circle (Escape, Backspace) closes it; Cross (Enter) too, with status
// kNoticeStartAgain, on which the wrapper starts the game again.
int ShowProgressScreen(const char* status_path) {
	if (!SDL_Init(SDL_INIT_VIDEO)) {
		std::fprintf(stderr, "progress screen: SDL_Init failed: %s\n", SDL_GetError());
		return 1;
	}
	SDL_Window* window = SDL_CreateWindow("KytyPS5-Native", 1280, 720, SDL_WINDOW_FULLSCREEN);
	MarkGamescopeWindow(window);
	// Vulkan, as the game and the videos: under gamescope with Steam unloaded an OpenGL window stays black.
	SDL_Renderer* renderer = window != nullptr ? SDL_CreateRenderer(window, "vulkan") : nullptr;
	if (renderer == nullptr && window != nullptr) {
		renderer = SDL_CreateRenderer(window, nullptr);
	}
	if (renderer == nullptr) {
		std::fprintf(stderr, "progress screen: no renderer: %s\n", SDL_GetError());
		SDL_DestroyWindow(window);
		SDL_Quit();
		return 1;
	}
	SDL_HideCursor();
	SDL_SetRenderVSync(renderer, 1);
	int result = 0;
	{
		const char*  base = SDL_GetBasePath();
		NoticeScreen screen(renderer, std::string(base != nullptr ? base : "") + "assets", ShortBuild(), DriverName(renderer));
		const pid_t  parent     = getppid();
		const char*  detached   = std::getenv("KYTYPS5_DETACHED"); // (Steam is unloaded, kytyps5-run.sh)
		SetupPrompt  prompt(detached == nullptr || *detached == '\0');
		uint64_t     missing_ns = 0, failed_ns = 0, cancelled_ns = 0, ended_ns = 0, shown_ns = 0, last_read = 0;
		bool         quit = false, pads_asked = false;
		NoticeStatus status;
		NoticeKeys   keys; // (Cross and Circle until it is known what is there)

		const NoticeKeys                keyboard {"Enter", "Esc"};
		std::optional<Link::SetupThere> there;
		while (!quit) {
			const uint64_t now = SDL_GetTicksNS();
			for (SDL_Event event; SDL_PollEvent(&event);) {
				if (event.type == SDL_EVENT_QUIT) {
					quit = true;
				} else if (event.type == SDL_EVENT_GAMEPAD_ADDED) {
					SDL_OpenGamepad(event.gdevice.which); // (closed by SDL_Quit)
					prompt.PadCame(SDL_GetTicksNS(), event.gdevice.which);
					keys     = KeysOf(event.gdevice.which); // (the last one that came or was pressed)
					shown_ns = shown_ns != 0 && now - ended_ns < 5'000'000'000 ? SDL_GetTicksNS() : shown_ns; // (opening one can take its time)
				} else if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
					prompt.PadWent(event.gdevice.which);
					if (!HasPad()) keys = keyboard;
				} else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE) {
					prompt.Pressed(event.common.timestamp, event.gbutton.which, SetupPrompt::Press::Steam);
				} else if (shown_ns != 0 && event.common.timestamp > shown_ns + 1'000'000'000) { // (a press before that was still meant for the game)
					const bool pad = event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN, key = event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat;
					if (pad) keys = KeysOf(event.gbutton.which);
					if (key) keys = keyboard;
					const bool yes = (pad && event.gbutton.button == SDL_GAMEPAD_BUTTON_SOUTH) || (key && (event.key.key == SDLK_RETURN || event.key.key == SDLK_KP_ENTER));
					const bool no  = (pad && event.gbutton.button == SDL_GAMEPAD_BUTTON_EAST) || (key && (event.key.key == SDLK_ESCAPE || event.key.key == SDLK_BACKSPACE));
					if (status.state == "ended") {
						quit   = quit || yes || no;
						result = yes ? kNoticeStartAgain : result;
					} else if ((yes || no) && prompt.Pressed(event.common.timestamp, pad ? event.gbutton.which : SetupPrompt::kKeyboard,
					                                         yes ? SetupPrompt::Press::Yes : SetupPrompt::Press::No)) {
						std::ofstream stop(std::string(status_path) + ".stop");
						stop << "stop\n";
						if (!stop.flush()) {
							std::fprintf(stderr, "progress screen: the stop could not be passed on\n");
							prompt.Failed();
						}
					}
				}
			}
			if (last_read == 0 || now - last_read > 100'000'000) {
				last_read = now;
				status    = ReadNotice(status_path);
				if (!status.present) {
					missing_ns = missing_ns == 0 ? now : missing_ns;
					if (now - missing_ns > 2'000'000'000) {
						break;
					}
				} else {
					missing_ns = 0;
				}
				if (status.state == "done" || getppid() != parent) {
					break;
				}
				if (status.state == "failed") {
					failed_ns = failed_ns == 0 ? now : failed_ns;
					if (now - failed_ns > 5'000'000'000) {
						break;
					}
				}
				if (status.state == "cancelled") {
					cancelled_ns = cancelled_ns == 0 ? now : cancelled_ns;
					if (now - cancelled_ns > 4'000'000'000) {
						break;
					}
				}
				prompt.Runs(status.present && status.state == "running");
				if (status.present && status.state == "running" && !there) there.emplace(std::getenv("KYTY_SETUP_TITLE"));
				if (there && there->Asked()) {
					(void)kill(parent, SIGTERM); // (kytyps5-run.sh ends the setup and starts no game)
					break;
				}
				if (status.state == "ended") {
					ended_ns = ended_ns == 0 ? now : ended_ns;
					if (now - ended_ns > 60'000'000'000) {
						break;
					}
				}
			}
			screen.Draw(status, static_cast<double>(now) / 1e9, prompt.Shows(), keys);
			SDL_RenderPresent(renderer);
			if (status.present && (status.state == "ended" || status.state == "running") && SDL_WasInit(SDL_INIT_GAMEPAD) == 0 && !pads_asked) {
				pads_asked = true; // (once the screen shows: opening a wireless pad can take seconds)
				SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
				// As for the game's window (window.cpp): a USB device that comes and goes must not stall the events.
				if (std::getenv("SDL_HIDAPI_UDEV") == nullptr) SDL_SetHint(SDL_HINT_HIDAPI_UDEV, "0");
				if (std::getenv("SDL_HIDAPI_LIBUSB") == nullptr) SDL_SetHint(SDL_HINT_HIDAPI_LIBUSB, "0");
				(void)SDL_InitSubSystem(SDL_INIT_GAMEPAD);
				shown_ns = SDL_GetTicksNS();
				prompt.Shown(shown_ns);
				if (!HasPad() && SDL_HasKeyboard()) keys = keyboard;
			}
		}
	}
	SDL_DestroyRenderer(renderer);
	SDL_DestroyWindow(window);
	SDL_Quit();
	return result;
}

} // namespace Libs::Graphics
