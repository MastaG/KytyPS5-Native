#include "graphics/presentation/openxrHeadset.h"

#include "common/emulatorConfig.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/commandBuffer.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/presentation/headsetLayout.h"
#include "graphics/presentation/headsetLenses.h"
#include "graphics/presentation/headsetLinkHost.h"
#include "graphics/presentation/headsetMenuPad.h"
#include "graphics/presentation/headsetOverlay.h"
#include "graphics/presentation/headsetPresses.h"
#include "graphics/presentation/headsetShake.h"
#include "graphics/presentation/headsetShared.h"
#include "graphics/presentation/link/link.h"
#include "graphics/presentation/link/settings.h"
#include "graphics/presentation/linkStatus.h"
#include "graphics/presentation/vrInput.h"
#include "libs/audioHeadphones.h"
#include "libs/controller.h"
#include "libs/audioTap.h"
#include "libs/hmd2.h"
#include "libs/hmd2Picture.h"
#include "libs/padPorts.h"

#define XR_USE_GRAPHICS_API_VULKAN
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fmt/format.h>
#include <memory>
#include <mutex>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace Libs::Vr {

namespace {

using namespace Libs::Graphics;

enum Action { TRIGGER, SQUEEZE, STICK, STICK_CLICK, PRIMARY, SECONDARY, MENU, GRIP, ACTION_COUNT };

// Touch controller bindings: the path under /user/hand/<side>/input/ per hand, or null.
constexpr struct {
	const char*  name;
	XrActionType type;
	const char*  path[2];
} ACTIONS[ACTION_COUNT] = {
    {"trigger", XR_ACTION_TYPE_FLOAT_INPUT, {"trigger/value", "trigger/value"}},
    {"squeeze", XR_ACTION_TYPE_FLOAT_INPUT, {"squeeze/value", "squeeze/value"}},
    {"thumbstick", XR_ACTION_TYPE_VECTOR2F_INPUT, {"thumbstick", "thumbstick"}},
    {"thumbstick_click", XR_ACTION_TYPE_BOOLEAN_INPUT, {"thumbstick/click", "thumbstick/click"}},
    {"primary", XR_ACTION_TYPE_BOOLEAN_INPUT, {"x/click", "a/click"}},
    {"secondary", XR_ACTION_TYPE_BOOLEAN_INPUT, {"y/click", "b/click"}},
    {"menu", XR_ACTION_TYPE_BOOLEAN_INPUT, {"menu/click", nullptr}},
    {"grip_pose", XR_ACTION_TYPE_POSE_INPUT, {"grip/pose", "grip/pose"}},
};

constexpr const char* HANDS[2] = {"left", "right"};

// Eye images move from the render thread to the headset thread through these. One is being written,
// one is the latest recorded frame and one may be held by the headset thread until the GPU is done.
constexpr int STAGING_COUNT = 3;

struct Staging {
	VulkanImage image;
	uint64_t    tick = 0;
	VrPose head; // The head pose the game last read, so the picture can be placed in the world.
	VrOptics optics; // The optics it last read: the field of view it drew the picture for.
	uint64_t state = 0; // The link's State::sequence of that head pose.
	// The link: what of the image is shown, whether that is one flat picture, and the tables of squeezed eyes.
	uint32_t                                  width = 0, height = 0;
	bool                                      flat  = false;
	std::shared_ptr<const Hmd2::SpreadTables> tables;
};

struct State: HeadsetShared {
	XrInstance  instance    = XR_NULL_HANDLE;
	XrSystemId  system      = XR_NULL_SYSTEM_ID;
	XrSession   session     = XR_NULL_HANDLE;
	XrSpace     view_space  = XR_NULL_HANDLE;
	XrSpace     local_space = XR_NULL_HANDLE;
	XrSpace     stage_space = XR_NULL_HANDLE; // Null when the runtime has no stage.
	XrSwapchain swapchain   = XR_NULL_HANDLE; // Two array layers, one per eye.
	std::vector<XrSwapchainImageVulkanKHR> swapchain_images;
	vk::Extent2D                           eye {};
	std::vector<std::string>               extensions[2]; // Vulkan instance and device extensions.
	PFN_xrGetVulkanGraphicsDeviceKHR       get_graphics_device = nullptr;

	GraphicContext*  graphics = nullptr;
	std::thread      thread; // (`running`: LinkMain's app is there)

	// Headset thread only.
	XrSessionState    session_state   = XR_SESSION_STATE_UNKNOWN;
	bool              session_running = false;
	uint64_t          shown_tick      = 0;
	VrPose            shown_head;
	VrOptics          shown_optics;
	vk::CommandPool   pool;
	vk::CommandBuffer command;
	vk::Fence         fence;

	std::mutex       mutex;
	Staging          staging[STAGING_COUNT];
	int              latest    = -1;
	int              held      = -1;
	MasterSemaphore* semaphore = nullptr;

	XrActionSet action_set = XR_NULL_HANDLE;
	XrAction    actions[ACTION_COUNT] {};
	XrPath      hand_path[2] {};
	XrSpace     grip_space[2] {};
	bool        gaze_extension = false; // XR_EXT_eye_gaze_interaction
	XrAction    gaze_action    = XR_NULL_HANDLE;
	XrSpace     gaze_space     = XR_NULL_HANDLE;

	std::string link_app; // The name the connected app gave. With input_mutex, as the next.
	std::string link_why; // Why the link that was asked for is not open.

	// With KYTY_VR_LINK the headset is on another machine and `thread` is LinkMain; `running` holds while an app is there.
	std::unique_ptr<Link::Host> link;
	std::atomic_bool            shaken {false}; // a new piece of haptic sound
	std::atomic_bool            link_open {false};
	std::condition_variable     queued; // a new `latest` or `wanted`, under `mutex`
	bool                        blank = false; // tell the app to show nothing, under `mutex`
	vk::Extent2D                wanted; // the size the title's pictures need, when the images are too small

	// Kyty's menu in that headset.
	std::atomic_bool                overlay_open {false}; // there is an `overlay`
	std::mutex                      overlay_mutex;
	std::shared_ptr<HeadsetOverlay> overlay; // while an app is there
	std::mutex                      menu_mutex;
	HeadsetMenuPad                  menu_pad;
};

State g;

uint64_t NowMs() {
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

// Whether the headset is an app's: by KytyLink, or by the link of headsetLink.h.
bool IsAnApps() {
	return Libs::Link::On() || g.link != nullptr;
}

// Under input_mutex. An app whose headset has stopped still takes pictures: without a word for a second the headset
// counts as taken off and its controllers as put down.
bool HeadsetTalksLocked() {
	return !IsAnApps() || NowMs() - g.state_ms < 1000;
}

bool Ok(XrResult result, const char* what) {
	if (XR_SUCCEEDED(result)) {
		return true;
	}
	char text[XR_MAX_RESULT_STRING_SIZE] = {};
	xrResultToString(g.instance, result, text);
	Log::WriteToConsoleAndLog(fmt::format("OpenXR: {} failed: {}\n", what, text));
	return false;
}

// Destroying the instance also destroys the session, spaces, swapchain and actions.
void DestroyInstance(const char* reason) {
	if (reason != nullptr) {
		Log::WriteToConsoleAndLog(
		    fmt::format("OpenXR: {}; showing the eye image in the window only\n", reason));
	}
	if (g.instance != XR_NULL_HANDLE) {
		xrDestroyInstance(g.instance);
	}
	g.instance = XR_NULL_HANDLE;
	g.session  = XR_NULL_HANDLE;
}

struct Access {
	vk::PipelineStageFlags2 stage;
	vk::AccessFlags2        access;
};

constexpr Access NO_ACCESS {vk::PipelineStageFlagBits2::eNone, vk::AccessFlagBits2::eNone};
constexpr Access TRANSFER {vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eNone};
constexpr Access TRANSFER_READ {vk::PipelineStageFlagBits2::eTransfer,
                                vk::AccessFlagBits2::eTransferRead};
constexpr Access TRANSFER_WRITE {vk::PipelineStageFlagBits2::eTransfer,
                                 vk::AccessFlagBits2::eTransferWrite};
constexpr Access COLOR_ATTACHMENT {vk::PipelineStageFlagBits2::eColorAttachmentOutput,
                                   vk::AccessFlagBits2::eColorAttachmentRead |
                                       vk::AccessFlagBits2::eColorAttachmentWrite};

void Barrier(vk::CommandBuffer command, vk::Image image, vk::ImageLayout from, vk::ImageLayout to,
             uint32_t layers, Access src, Access dst) {
	vk::ImageMemoryBarrier2 barrier {};
	barrier.srcStageMask        = src.stage;
	barrier.srcAccessMask       = src.access;
	barrier.dstStageMask        = dst.stage;
	barrier.dstAccessMask       = dst.access;
	barrier.oldLayout           = from;
	barrier.newLayout           = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image               = image;
	barrier.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, layers};
	vk::DependencyInfo dependency {};
	dependency.imageMemoryBarrierCount = 1;
	dependency.pImageMemoryBarriers    = &barrier;
	command.pipelineBarrier2(dependency);
}

VrPose FromXr(const XrPosef& pose) {
	const auto& [q, p] = pose;
	return {true, {q.x, q.y, q.z, q.w}, {p.x, p.y, p.z}};
}

XrPosef ToXr(const VrPose& pose) {
	const auto [x, y, z, w] = pose.orientation;
	const auto [px, py, pz] = pose.position;
	return {{x, y, z, w}, {px, py, pz}};
}

VrPose Locate(XrSpace space, XrTime time, XrSpace base = g.local_space,
              XrSpaceLocationFlags required = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) {
	XrSpaceLocation location {XR_TYPE_SPACE_LOCATION};
	if (base != XR_NULL_HANDLE && XR_SUCCEEDED(xrLocateSpace(space, base, time, &location)) &&
	    (location.locationFlags & required) == required) {
		return FromXr(location.pose);
	}
	return {};
}

// The swapchain stores the eyes in a gamma-encoded format, so a raw copy of the display-encoded
// game image comes out right. Staging uses the same layout with UNORM, which a blit writes from the
// raw UNORM or float presentation frame without conversion.
bool CreateSwapchain() {
	uint32_t count = 0;
	xrEnumerateSwapchainFormats(g.session, 0, &count, nullptr);
	std::vector<int64_t> formats(count);
	xrEnumerateSwapchainFormats(g.session, count, &count, formats.data());
	constexpr std::pair<vk::Format, vk::Format> candidates[] = {
	    {vk::Format::eR8G8B8A8Srgb, vk::Format::eR8G8B8A8Unorm},
	    {vk::Format::eB8G8R8A8Srgb, vk::Format::eB8G8R8A8Unorm},
	    {vk::Format::eR8G8B8A8Unorm, vk::Format::eR8G8B8A8Unorm},
	    {vk::Format::eB8G8R8A8Unorm, vk::Format::eB8G8R8A8Unorm},
	};
	const auto* format =
	    std::find_if(std::begin(candidates), std::end(candidates), [&](const auto& c) {
		    return std::find(formats.begin(), formats.end(), static_cast<int64_t>(c.first)) !=
			       formats.end();
	    });
	if (format == std::end(candidates)) {
		return false;
	}
	XrSwapchainCreateInfo info {XR_TYPE_SWAPCHAIN_CREATE_INFO};
	info.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT;
	info.format     = static_cast<int64_t>(format->first);
	info.sampleCount = 1;
	info.width       = g.eye.width;
	info.height      = g.eye.height;
	info.faceCount   = 1;
	info.arraySize   = 2;
	info.mipCount    = 1;
	if (!Ok(xrCreateSwapchain(g.session, &info, &g.swapchain), "xrCreateSwapchain")) {
		return false;
	}
	xrEnumerateSwapchainImages(g.swapchain, 0, &count, nullptr);
	g.swapchain_images.assign(count, {XR_TYPE_SWAPCHAIN_IMAGE_VULKAN_KHR});
	xrEnumerateSwapchainImages(
	    g.swapchain, count, &count,
	    reinterpret_cast<XrSwapchainImageBaseHeader*>(g.swapchain_images.data()));

	vk::ImageCreateInfo staging {};
	staging.imageType   = vk::ImageType::e2D;
	staging.format      = format->second;
	staging.extent      = vk::Extent3D {g.eye.width * 2, g.eye.height, 1};
	staging.mipLevels   = 1;
	staging.arrayLayers = 1;
	staging.samples     = vk::SampleCountFlagBits::e1;
	staging.tiling      = vk::ImageTiling::eOptimal;
	staging.usage = vk::ImageUsageFlagBits::eTransferSrc | vk::ImageUsageFlagBits::eTransferDst;
	for (auto& slot: g.staging) {
		if (!g.graphics->CreateImage(staging, slot.image)) {
			return false;
		}
	}
	Log::WriteToConsoleAndLog(fmt::format("OpenXR: eye swapchain {}x{} {}\n", g.eye.width,
	                                      g.eye.height, vk::to_string(format->first)));
	return true;
}

// The eye tracker, before the action sets are attached. Without one the title is told so.
void CreateGaze() {
	XrSystemEyeGazeInteractionPropertiesEXT gaze {XR_TYPE_SYSTEM_EYE_GAZE_INTERACTION_PROPERTIES_EXT};
	XrSystemProperties                      properties {XR_TYPE_SYSTEM_PROPERTIES, &gaze};
	if (!g.gaze_extension || XR_FAILED(xrGetSystemProperties(g.instance, g.system, &properties)) ||
	    gaze.supportsEyeGazeInteraction != XR_TRUE) {
		Log::WriteToConsoleAndLog("OpenXR: no eye tracking; a title's foveation stays in the middle\n");
		return;
	}
	XrActionCreateInfo info {XR_TYPE_ACTION_CREATE_INFO};
	info.actionType = XR_ACTION_TYPE_POSE_INPUT;
	std::strcpy(info.actionName, "gaze");
	std::strcpy(info.localizedActionName, "Gaze");
	XrPath path = XR_NULL_PATH;
	xrStringToPath(g.instance, "/user/eyes_ext/input/gaze_ext/pose", &path);
	XrInteractionProfileSuggestedBinding suggested {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
	xrStringToPath(g.instance, "/interaction_profiles/ext/eye_gaze_interaction", &suggested.interactionProfile);
	if (!Ok(xrCreateAction(g.action_set, &info, &g.gaze_action), "gaze action")) {
		g.gaze_action = XR_NULL_HANDLE;
		return;
	}
	const XrActionSuggestedBinding binding {g.gaze_action, path};
	suggested.countSuggestedBindings = 1;
	suggested.suggestedBindings      = &binding;
	XrActionSpaceCreateInfo space {XR_TYPE_ACTION_SPACE_CREATE_INFO};
	space.action            = g.gaze_action;
	space.poseInActionSpace = {{0, 0, 0, 1}, {0, 0, 0}};
	if (!Ok(xrSuggestInteractionProfileBindings(g.instance, &suggested), "suggest gaze binding") ||
	    !Ok(xrCreateActionSpace(g.session, &space, &g.gaze_space), "gaze space")) {
		g.gaze_space = XR_NULL_HANDLE;
		return;
	}
	Log::WriteToConsoleAndLog("OpenXR: eye tracking drives a title's foveation\n");
}

// The headset's field of view and eye distance. They can change while it is worn.
void MeasureOptics(XrTime time) {
	XrViewLocateInfo locate {XR_TYPE_VIEW_LOCATE_INFO};
	locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
	locate.displayTime           = time;
	locate.space                 = g.view_space;
	XrViewState state {XR_TYPE_VIEW_STATE};
	XrView      eyes[2] {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
	uint32_t    count = 0;
	if (XR_FAILED(xrLocateViews(g.session, &locate, &state, 2, &count, eyes)) || count != 2 ||
	    (state.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) == 0) {
		return;
	}
	const auto tangents = [](const XrFovf& f, float (&t)[4]) {
		t[0] = std::tan(-f.angleLeft);
		t[1] = std::tan(f.angleRight);
		t[2] = std::tan(f.angleUp);
		t[3] = std::tan(-f.angleDown);
	};
	float left[4], right[4];
	tangents(eyes[0].fov, left);
	tangents(eyes[1].fov, right);
	const auto &a = eyes[0].pose.position, &b = eyes[1].pose.position;
	const float distance = std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z));
	std::lock_guard lock(g.input_mutex);
	const VrOptics  before = g.optics;
	const bool      ok     = CombineEyes(left, right, distance, g.optics);
	static bool     told   = false;
	if (!told) {
		told = true;
		Log::WriteToConsoleAndLog(fmt::format("OpenXR: field of view (tangents) out {:.3f} in {:.3f} top {:.3f} bottom {:.3f}, eyes {:.1f} mm apart{}\n",
		                                      std::max(left[0], right[1]), std::max(left[1], right[0]), std::max(left[2], right[2]),
		                                      std::max(left[3], right[3]), distance * 1000.0f,
		                                      ok ? "" : fmt::format(": not used, the title gets out {:.3f} in {:.3f}", before.out, before.in)));
	}
}

bool CreateInput() {
	XrActionSetCreateInfo set {XR_TYPE_ACTION_SET_CREATE_INFO};
	std::strcpy(set.actionSetName, "gameplay");
	std::strcpy(set.localizedActionSetName, "Gameplay");
	if (!Ok(xrCreateActionSet(g.instance, &set, &g.action_set), "xrCreateActionSet")) {
		return false;
	}
	for (int hand = 0; hand < 2; hand++) {
		xrStringToPath(g.instance, fmt::format("/user/hand/{}", HANDS[hand]).c_str(),
		               &g.hand_path[hand]);
	}
	std::vector<XrActionSuggestedBinding> bindings;
	for (int i = 0; i < ACTION_COUNT; i++) {
		XrActionCreateInfo info {XR_TYPE_ACTION_CREATE_INFO};
		info.actionType          = ACTIONS[i].type;
		info.countSubactionPaths = 2;
		info.subactionPaths      = g.hand_path;
		std::strcpy(info.actionName, ACTIONS[i].name);
		std::strcpy(info.localizedActionName, ACTIONS[i].name);
		if (!Ok(xrCreateAction(g.action_set, &info, &g.actions[i]), "xrCreateAction")) {
			return false;
		}
		for (int hand = 0; hand < 2; hand++) {
			if (ACTIONS[i].path[hand] != nullptr) {
				XrPath path = XR_NULL_PATH;
				xrStringToPath(
				    g.instance,
				    fmt::format("/user/hand/{}/input/{}", HANDS[hand], ACTIONS[i].path[hand])
				        .c_str(),
				    &path);
				bindings.push_back({g.actions[i], path});
			}
		}
	}
	XrInteractionProfileSuggestedBinding suggested {XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
	xrStringToPath(g.instance, "/interaction_profiles/oculus/touch_controller",
	               &suggested.interactionProfile);
	suggested.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
	suggested.suggestedBindings      = bindings.data();
	CreateGaze();
	XrSessionActionSetsAttachInfo attach {XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
	attach.countActionSets = 1;
	attach.actionSets      = &g.action_set;
	if (!Ok(xrSuggestInteractionProfileBindings(g.instance, &suggested), "suggest bindings") ||
	    !Ok(xrAttachSessionActionSets(g.session, &attach), "attach action sets")) {
		return false;
	}
	for (int hand = 0; hand < 2; hand++) {
		XrActionSpaceCreateInfo space {XR_TYPE_ACTION_SPACE_CREATE_INFO};
		space.action            = g.actions[GRIP];
		space.subactionPath     = g.hand_path[hand];
		space.poseInActionSpace = {{0, 0, 0, 1}, {0, 0, 0}};
		if (!Ok(xrCreateActionSpace(g.session, &space, &g.grip_space[hand]), "grip space")) {
			return false;
		}
	}
	return true;
}

// The head is tracked while the frame loop runs; the controllers only while the session has focus.
void PollInput(XrTime time) {
	const auto head = Locate(g.view_space, time);
	// The local floor and stage systems also use the position.
	const auto origin_in_stage =
	    Locate(g.local_space, time, g.stage_space,
	           XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT);
	MeasureOptics(time);
	VrGaze            gaze;
	VrControllerInput input[2];
	XrActiveActionSet active {g.action_set, XR_NULL_PATH};
	XrActionsSyncInfo sync {XR_TYPE_ACTIONS_SYNC_INFO};
	sync.countActiveActionSets = 1;
	sync.activeActionSets      = &active;
	if (g.action_set != XR_NULL_HANDLE && g.session_state == XR_SESSION_STATE_FOCUSED &&
	    XR_SUCCEEDED(xrSyncActions(g.session, &sync))) {
		if (g.gaze_space != XR_NULL_HANDLE) {
			XrActionStateGetInfo info {XR_TYPE_ACTION_STATE_GET_INFO};
			info.action = g.gaze_action;
			XrActionStatePose pose {XR_TYPE_ACTION_STATE_POSE};
			if (XR_SUCCEEDED(xrGetActionStatePose(g.session, &info, &pose)) && pose.isActive == XR_TRUE) {
				gaze = GazeOf(Locate(g.gaze_space, time, g.view_space,
				                     XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_TRACKED_BIT));
			}
		}
		for (int hand = 0; hand < 2; hand++) {
			const auto get = [&](Action action, auto read, auto state) {
				XrActionStateGetInfo info {XR_TYPE_ACTION_STATE_GET_INFO};
				info.action        = g.actions[action];
				info.subactionPath = g.hand_path[hand];
				read(g.session, &info, &state);
				return state;
			};
			const auto value = [&](Action action) {
				return get(action, xrGetActionStateFloat,
				           XrActionStateFloat {XR_TYPE_ACTION_STATE_FLOAT})
				    .currentState;
			};
			const auto flag = [&](Action action) {
				return get(action, xrGetActionStateBoolean,
				           XrActionStateBoolean {XR_TYPE_ACTION_STATE_BOOLEAN})
				           .currentState == XR_TRUE;
			};
			const auto stick = get(STICK, xrGetActionStateVector2f,
			                       XrActionStateVector2f {XR_TYPE_ACTION_STATE_VECTOR2F});
			auto&      out   = input[hand];
			out.trigger      = value(TRIGGER);
			out.squeeze      = value(SQUEEZE);
			out.stick_x      = stick.currentState.x;
			out.stick_y      = stick.currentState.y;
			out.stick_click  = flag(STICK_CLICK);
			out.primary      = flag(PRIMARY);
			out.secondary    = flag(SECONDARY);
			out.menu         = flag(MENU);
			out.pose         = Locate(g.grip_space[hand], time);
			out.connected =
			    get(GRIP, xrGetActionStatePose, XrActionStatePose {XR_TYPE_ACTION_STATE_POSE})
			        .isActive == XR_TRUE;
			const auto put = [&](bool down, uint32_t button) { out.buttons |= down ? button : 0u; };
			put(out.primary, hand == 0 ? VR_BUTTON_X : VR_BUTTON_A);
			put(out.secondary, hand == 0 ? VR_BUTTON_Y : VR_BUTTON_B);
			put(out.menu, VR_BUTTON_MENU);
			put(out.squeeze > 0.5f, VR_BUTTON_BUMPER);
			put(out.stick_click, VR_BUTTON_STICK);
		}
	}
	std::lock_guard lock(g.input_mutex);
	g.head            = head;
	g.origin_in_stage = origin_in_stage;
	g.gaze            = gaze;
	g.input[0]        = input[0];
	g.input[1]        = input[1];
	g.input[0].at_ms = g.input[1].at_ms = g.clock.Step(NowMs());
}

void HandleEvents() {
	for (XrEventDataBuffer event {XR_TYPE_EVENT_DATA_BUFFER};
	     xrPollEvent(g.instance, &event) == XR_SUCCESS; event = {XR_TYPE_EVENT_DATA_BUFFER}) {
		if (event.type == XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING) {
			g.running = false;
			continue;
		}
		if (event.type != XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED) {
			continue;
		}
		g.session_state = reinterpret_cast<const XrEventDataSessionStateChanged&>(event).state;
		LOGF("OpenXR: session state %d\n", static_cast<int>(g.session_state));
		switch (g.session_state) {
			case XR_SESSION_STATE_READY: {
				XrSessionBeginInfo begin {XR_TYPE_SESSION_BEGIN_INFO};
				begin.primaryViewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
				g.session_running = Ok(xrBeginSession(g.session, &begin), "xrBeginSession");
				break;
			}
			case XR_SESSION_STATE_STOPPING: {
				xrEndSession(g.session);
				g.session_running = false;
				std::lock_guard lock(g.input_mutex);
				g.head     = {};
				g.gaze     = {};
				g.input[0] = {};
				g.input[1] = {};
				break;
			}
			case XR_SESSION_STATE_EXITING:
			case XR_SESSION_STATE_LOSS_PENDING: g.running = false; break;
			default: break;
		}
	}
}

bool CopyToSwapchain(const VulkanImage& staging) {
	uint32_t                    image = 0;
	XrSwapchainImageAcquireInfo acquire {XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
	{
		Common::LockGuard queue_lock(g.graphics->queue_mutex);
		if (!Ok(xrAcquireSwapchainImage(g.swapchain, &acquire, &image), "acquire")) {
			return false;
		}
	}
	XrSwapchainImageWaitInfo wait {XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
	wait.timeout = XR_INFINITE_DURATION;
	bool copied  = Ok(xrWaitSwapchainImage(g.swapchain, &wait), "wait swapchain image");
	if (copied) {
		const auto target = g.swapchain_images[image].image;
		(void)g.command.reset();
		vk::CommandBufferBeginInfo begin {};
		begin.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
		(void)g.command.begin(&begin);
		Barrier(g.command, target, vk::ImageLayout::eUndefined,
		        vk::ImageLayout::eTransferDstOptimal, 2, NO_ACCESS, TRANSFER_WRITE);
		vk::ImageCopy copies[2] {};
		for (uint32_t eye = 0; eye < 2; eye++) {
			copies[eye].srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
			copies[eye].srcOffset = vk::Offset3D {static_cast<int32_t>(eye * g.eye.width), 0, 0};
			copies[eye].dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, eye, 1};
			copies[eye].extent         = vk::Extent3D {g.eye.width, g.eye.height, 1};
		}
		g.command.copyImage(staging.image, vk::ImageLayout::eTransferSrcOptimal, target,
		                    vk::ImageLayout::eTransferDstOptimal, 2, copies);
		Barrier(g.command, target, vk::ImageLayout::eTransferDstOptimal,
		        vk::ImageLayout::eColorAttachmentOptimal, 2, TRANSFER_WRITE, COLOR_ATTACHMENT);
		(void)g.command.end();
		vk::SubmitInfo submit {};
		submit.commandBufferCount = 1;
		submit.pCommandBuffers    = &g.command;
		(void)g.graphics->device.resetFences(1, &g.fence);
		vk::Result result {};
		{
			Common::LockGuard queue_lock(g.graphics->queue_mutex);
			result = g.graphics->queue.submit(1, &submit, g.fence);
		}
		copied = result == vk::Result::eSuccess &&
		         g.graphics->device.waitForFences(1, &g.fence, VK_TRUE, UINT64_MAX) ==
		             vk::Result::eSuccess;
	}
	XrSwapchainImageReleaseInfo release {XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
	Common::LockGuard           queue_lock(g.graphics->queue_mutex);
	return Ok(xrReleaseSwapchainImage(g.swapchain, &release), "release") && copied;
}

// Holds the newest recorded eye image until the GPU has finished it, without waiting, then copies
// it into the swapchain. The swapchain keeps the last copy, so frames in between show it again.
bool UpdateSwapchain() {
	int              index     = -1;
	MasterSemaphore* semaphore = nullptr;
	{
		std::lock_guard lock(g.mutex);
		if (g.held < 0 && g.latest >= 0 && g.staging[g.latest].tick != g.shown_tick) {
			g.held = g.latest;
		}
		index     = g.held;
		semaphore = g.semaphore;
	}
	if (index >= 0) {
		const auto& slot = g.staging[index];
		semaphore->Refresh();
		if (semaphore->IsFree(slot.tick)) {
			if (CopyToSwapchain(slot.image)) {
				g.shown_tick = slot.tick;
				g.shown_head = slot.head;
				g.shown_optics = slot.optics;
			}
			std::lock_guard lock(g.mutex);
			g.held = -1;
		}
	}
	return g.shown_tick != 0;
}

// The game drew the picture for the head pose it read, so it is placed in the world at that pose
// and the runtime reprojects it as the head moves. Eye offsets come from the runtime.
void PlaceViews(XrTime time, XrCompositionLayerProjection& layer,
                XrCompositionLayerProjectionView (&views)[2]) {
	XrViewLocateInfo locate {XR_TYPE_VIEW_LOCATE_INFO};
	locate.viewConfigurationType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
	locate.displayTime           = time;
	locate.space                 = g.view_space;
	XrViewState state {XR_TYPE_VIEW_STATE};
	XrView      located[2] {{XR_TYPE_VIEW}, {XR_TYPE_VIEW}};
	uint32_t    count = 0;
	const bool  valid =
	    XR_SUCCEEDED(xrLocateViews(g.session, &locate, &state, 2, &count, located)) &&
	    (state.viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT) != 0;
	const auto& head = g.shown_head;
	// The outer side of each eye is its temporal side: left for the left eye.
	const auto& optics = g.shown_optics;
	const float out    = std::atan(optics.out);
	const float in     = std::atan(optics.in);
	const float top    = std::atan(optics.top);
	const float bottom = std::atan(optics.bottom);
	for (int eye = 0; eye < 2; eye++) {
		const float side = eye == 0 ? -optics.eye_offset_m : optics.eye_offset_m;
		auto&       view = views[eye];
		view.pose        = valid ? located[eye].pose : XrPosef {{0, 0, 0, 1}, {side, 0, 0}};
		if (head.valid) {
			view.pose = ToXr(Compose(head, FromXr(view.pose)));
		}
		view.fov                = {eye == 0 ? -out : -in, eye == 0 ? in : out, top, -bottom};
		view.subImage.swapchain = g.swapchain;
		view.subImage.imageRect = {
		    {0, 0}, {static_cast<int32_t>(g.eye.width), static_cast<int32_t>(g.eye.height)}};
		view.subImage.imageArrayIndex = static_cast<uint32_t>(eye);
	}
	layer.space     = head.valid ? g.local_space : g.view_space;
	layer.viewCount = 2;
	layer.views     = views;
}

void ThreadMain() {
	while (g.running) {
		HandleEvents();
		XrFrameWaitInfo wait {XR_TYPE_FRAME_WAIT_INFO};
		XrFrameState    frame {XR_TYPE_FRAME_STATE};
		if (!g.session_running || !Ok(xrWaitFrame(g.session, &wait, &frame), "xrWaitFrame")) {
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			continue;
		}
		PollInput(frame.predictedDisplayTime);
		XrFrameBeginInfo begin {XR_TYPE_FRAME_BEGIN_INFO};
		{
			Common::LockGuard queue_lock(g.graphics->queue_mutex);
			if (!Ok(xrBeginFrame(g.session, &begin), "xrBeginFrame")) {
				continue;
			}
		}
		XrCompositionLayerProjection     layer {XR_TYPE_COMPOSITION_LAYER_PROJECTION};
		XrCompositionLayerProjectionView views[2] {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
		                                           {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
		const auto*    layers = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&layer);
		XrFrameEndInfo end {XR_TYPE_FRAME_END_INFO};
		end.displayTime          = frame.predictedDisplayTime;
		end.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
		if (frame.shouldRender == XR_TRUE && UpdateSwapchain()) {
			PlaceViews(frame.predictedDisplayTime, layer, views);
			end.layerCount = 1;
			end.layers     = &layers;
		}
		Common::LockGuard queue_lock(g.graphics->queue_mutex);
		(void)Ok(xrEndFrame(g.session, &end), "xrEndFrame");
	}
}

// Holds the newest picture that was not sent yet; -1 when none came within a while.
int HoldLatest(uint64_t sent) {
	std::unique_lock lock(g.mutex);
	const auto       fresh = [&] { return g.latest >= 0 && g.staging[g.latest].tick != sent; };
	if (!g.queued.wait_for(lock, std::chrono::milliseconds(100), [&] { return !g.running || g.wanted.width != 0 || fresh(); }) || !g.running || !fresh()) {
		return -1;
	}
	g.held = g.latest;
	return g.held;
}

// Waits until the GPU has done everything up to `tick`. False when it does not get there: the title may be ending.
bool WaitForTick(uint64_t tick) {
	auto* semaphore = [] {
		std::lock_guard lock(g.mutex);
		return g.semaphore;
	}();
	for (int i = 0; i < 20000 && g.link_open; i++) {
		semaphore->Refresh();
		if (semaphore->IsFree(tick)) {
			return true;
		}
		std::this_thread::sleep_for(std::chrono::microseconds(100));
	}
	return false;
}

// The link's buttons are taken as they are (GotState).
static_assert(std::array<uint32_t, 12> {VR_BUTTON_A, VR_BUTTON_B, VR_BUTTON_X, VR_BUTTON_Y, VR_BUTTON_UP, VR_BUTTON_DOWN, VR_BUTTON_LEFT, VR_BUTTON_RIGHT, VR_BUTTON_BUMPER, VR_BUTTON_MENU,
                                        VR_BUTTON_VIEW, VR_BUTTON_STICK} ==
              std::array<uint32_t, 12> {Link::HAND_A, Link::HAND_B, Link::HAND_X, Link::HAND_Y, Link::HAND_UP, Link::HAND_DOWN, Link::HAND_LEFT, Link::HAND_RIGHT, Link::HAND_BUMPER, Link::HAND_MENU,
                                        Link::HAND_VIEW, Link::HAND_STICK});

void GotState(const Link::State& s) {
	const auto pose = [](const Link::Pose& p) {
		return VrPose {p.valid != 0, {p.orientation[0], p.orientation[1], p.orientation[2], p.orientation[3]}, {p.position[0], p.position[1], p.position[2]}};
	};
	const auto&     o        = s.optics;
	const float     left[4]  = {o.out, o.in, o.top, o.bottom};
	const float     right[4] = {o.in, o.out, o.top, o.bottom};
	std::lock_guard lock(g.input_mutex);
	g.state_ms        = NowMs();
	g.head            = pose(s.head);
	g.origin_in_stage = pose(s.origin_in_stage);
	g.gaze            = {s.gaze_valid != 0, {s.gaze[0], s.gaze[1], s.gaze[2]}};
	g.state           = s.sequence;
	g.worn            = s.worn != 0;
	for (int i = 0; i < 2; i++) {
		const auto& h = s.hands[i];
		auto&       c = g.input[i];
		c             = {};
		c.connected   = h.connected != 0;
		c.pose        = pose(h.pose);
		c.trigger     = h.trigger;
		c.squeeze     = (h.buttons & Link::HAND_BUMPER) != 0 ? 1.0f : h.squeeze;
		c.stick_x     = h.stick_x;
		c.stick_y     = h.stick_y;
		c.stick_click = (h.buttons & Link::HAND_STICK) != 0;
		c.buttons     = h.buttons;
		c.has         = h.has;
	}
	g.come_back.Step(g.input); // (it is not new after a gap in the link: a throttle held through it is still held)
	SenseButtons(g.input);
	g.input[0].at_ms = g.input[1].at_ms = g.clock.Step(g.state_ms);
	Controller::g_headset_vibration_port.store(g.input[0].connected || g.input[1].connected, std::memory_order_relaxed);
	(void)CombineEyes(left, right, o.eye_offset_m * 2.0f, g.optics);
}

} // namespace

// The headset's controllers in Kyty's menu and dialogs: as the events of a pad of their own (window.cpp keeps them from the
// title, which reads the controllers itself).
void FeedHeadsetMenu() {
	if (!OpenXrOverlayAllowed()) {
		return;
	}
	const auto which = static_cast<SDL_JoystickID>(Controller::HEADSET_PAD_ID);
	const auto press = [which](HeadsetMenuPad::Button button, bool down) {
		static constexpr SDL_GamepadButton BUTTONS[HeadsetMenuPad::BUTTON_COUNT] = {
		    SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH,
		    SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_START, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
		    SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT};
		SDL_Event event {};
		event.type           = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
		event.gbutton.which  = which;
		event.gbutton.button = static_cast<Uint8>(BUTTONS[button]);
		event.gbutton.down   = down;
		SDL_PushEvent(&event);
	};
	const auto stick = [which](float x, float y) {
		for (const auto& [axis, value]: {std::pair {SDL_GAMEPAD_AXIS_RIGHTX, x}, std::pair {SDL_GAMEPAD_AXIS_RIGHTY, -y}}) { // (a pad's counts downwards)
			SDL_Event event {};
			event.type        = SDL_EVENT_GAMEPAD_AXIS_MOTION;
			event.gaxis.which = which;
			event.gaxis.axis  = static_cast<Uint8>(axis);
			event.gaxis.value = static_cast<Sint16>(std::clamp(value, -1.0f, 1.0f) * 32767.0f);
			SDL_PushEvent(&event);
		}
	};
	std::lock_guard lock(g.menu_mutex); // (also around the reading: two threads come here, and the later one has to be the newer)
	const bool      on = OpenXrSwitchedOn();
	g.menu_pad.Step(on ? OpenXrGetController(0) : VrControllerInput {}, on ? OpenXrGetController(1) : VrControllerInput {}, Controller::HeadsetPadsHeld(), press, stick);
}

HeadsetShake::Hands ControllersShake() {
	const float strength = Controller::GetSettingScale(Controller::Setting::VibrationIntensity);
	// (a title that opened Sense controllers has no pad of this machine in their place)
	const bool      theirs = Controller::PadVrPortsOpen() || Controller::HeadsetPadsInUse();
	std::lock_guard lock(g.input_mutex);
	return g.shake.Now(theirs && g.worn && HeadsetTalksLocked(), strength, NowMs());
}

namespace {

// No commands are recorded into the link's images from here on (the caller sees to that), and those recorded before have been carried out. False when the
// GPU does not get there. Under no lock.
bool LinkImagesAtRest() {
	uint64_t last = 0;
	{
		std::lock_guard lock(g.mutex);
		g.latest = -1;
		for (const auto& slot: g.staging) {
			last = std::max(last, slot.tick);
		}
	}
	return last == 0 || WaitForTick(last);
}

// Images large enough for what the title shows.
bool LinkImages(VulkanImage* const (&slots)[Link::Host::SLOTS]) {
	vk::Extent2D size;
	{
		std::lock_guard lock(g.mutex); // (nothing is recorded into them while `wanted` is set)
		size = {std::max(g.wanted.width, slots[0]->image != nullptr ? slots[0]->extent.width : 0u), std::max(g.wanted.height, slots[0]->image != nullptr ? slots[0]->extent.height : 0u)};
	}
	if (!LinkImagesAtRest() || !g.link->MakeImages(size.width, size.height, slots)) {
		return false;
	}
	std::lock_guard lock(g.mutex);
	g.wanted = {};
	return true;
}

// The tables of both eyes as the link carries them.
std::vector<uint16_t> LinkTables(const Hmd2::SpreadTables& t) {
	std::vector<uint16_t> out;
	out.reserve(2 * (t.columns[0].size() + t.rows[0].size()));
	for (size_t eye = 0; eye < 2; eye++) {
		for (const auto* table: {&t.columns[eye], &t.rows[eye]}) {
			for (const float v: *table) {
				out.push_back(static_cast<uint16_t>(v * 65535.0f + 0.5f));
			}
		}
	}
	return out;
}

// The machine's sound on its way to the app: the audio thread leaves it here and must not wait for the network.
class SoundSender {
public:
	SoundSender() {
		m_thread = std::thread([this] { Main(); });
		Audio::Tap::Listen([this](std::span<const float> stereo, int rate) { return Take(stereo, rate); });
	}
	~SoundSender() {
		Audio::Tap::Stop();
		Audio::Headphones::SetHeadset(false);
		{
			std::lock_guard lock(m_mutex);
			m_run = false;
		}
		m_more.notify_all();
		m_thread.join();
		LOGF("headset link: %llu ms of sound sent, %llu pieces left out\n", static_cast<unsigned long long>(m_sent_ms), static_cast<unsigned long long>(m_left_out));
	}
	SoundSender(const SoundSender&)            = delete;
	SoundSender& operator=(const SoundSender&) = delete;

private:
	struct Piece {
		uint32_t             rate = 0;
		std::vector<int16_t> stereo;
	};
	// Audio thread. The headset gets the sound while the title is in it.
	bool Take(std::span<const float> stereo, int rate) {
		if (OpenXrHeadsetState() != HeadsetState::Worn || stereo.size() / 2 > Link::MAX_SOUND_FRAMES) {
			return false;
		}
		Piece piece;
		piece.rate = static_cast<uint32_t>(rate);
		piece.stereo.resize(stereo.size());
		std::transform(stereo.begin(), stereo.end(), piece.stereo.begin(), [](float v) { return static_cast<int16_t>(std::lround(v * 32767.0f)); });
		{
			std::lock_guard lock(m_mutex);
			if (m_pieces.size() >= MOST) {
				m_pieces.pop_front(); // the network is behind: old sound is worth nothing
				m_left_out++;
			}
			m_pieces.push_back(std::move(piece));
		}
		m_more.notify_one();
		return true;
	}
	void Main() {
		std::unique_lock lock(m_mutex);
		while (true) {
			m_more.wait(lock, [this] { return !m_run || !m_pieces.empty(); });
			if (!m_run) {
				return;
			}
			const Piece piece = std::move(m_pieces.front());
			m_pieces.pop_front();
			lock.unlock();
			const bool ok = g.link->SendSound(piece.rate, piece.stereo); // (a lost connection is noticed by the pictures' side)
			lock.lock();
			m_sent_ms += ok ? piece.stereo.size() * 500 / piece.rate : 0;
		}
	}
	static constexpr size_t MOST = 16; // pieces: a tenth to a third of a second
	std::thread             m_thread;
	std::mutex              m_mutex;
	std::condition_variable m_more;
	std::deque<Piece>       m_pieces;
	bool                    m_run      = true;
	uint64_t                m_sent_ms  = 0;
	uint64_t                m_left_out = 0;
};

// Sends how the controllers shake: at each piece of the title's haptic sound (about 190 a second), when its motors change, and twice a second as a
// sign of life, by which the app sees that the emulator is there.
class ShakeSender {
public:
	ShakeSender(): m_thread([this] { Main(); }) {}
	~ShakeSender() {
		m_run    = false;
		g.shaken = true;
		g.shaken.notify_all();
		m_thread.join();
	}
	ShakeSender(const ShakeSender&)            = delete;
	ShakeSender& operator=(const ShakeSender&) = delete;
	// A look at the motors, which come without a sign of their own.
	static void Look() {
		g.shaken = true;
		g.shaken.notify_one();
	}

private:
	void Main() {
		Link::Vibrate last;
		uint64_t      last_ms = 0;
		while (true) {
			g.shaken.wait(false);
			g.shaken = false;
			if (!m_run) {
				return;
			}
			const auto          shake = ControllersShake();
			const Link::Vibrate now {shake.left, shake.right, shake.left_hz, shake.right_hz};
			if (std::memcmp(&now, &last, sizeof(now)) != 0 || NowMs() - last_ms > 500) {
				last    = now;
				last_ms = NowMs();
				(void)g.link->SendVibrate(now); // (a lost connection is noticed by the pictures' side)
			}
		}
	}
	std::atomic_bool m_run {true};
	std::thread      m_thread; // last: it uses what stands above
};

// The headset of an app on another machine: its state comes in on a thread of its own, the pictures go out here, always
// the newest. Between two apps the title sees no headset tracking, as without a runtime.
void LinkMain() {
	VulkanImage* const slots[Link::Host::SLOTS] = {&g.staging[0].image, &g.staging[1].image, &g.staging[2].image};
	static_assert(Link::Host::SLOTS == STAGING_COUNT);
	while (g.link_open) {
		Link::Hello hello;
		if (!g.link->Accept(hello, g.link_open)) {
			break;
		}
		{
			std::lock_guard lock(g.mutex);
			g.latest  = -1;
			g.held    = -1;
			g.blank   = false;
			g.running = true;
		}
		const std::string name = LinkAppName(hello.name); // (it goes into the log and the menu)
		{
			std::lock_guard lock(g.input_mutex);
			g.link_app = name;
		}
		g_link_revision++;
		Log::WriteToConsoleAndLog(fmt::format("headset link: '{}' connected, shows {}x{} an eye, {:.2f} bits a pixel and at most {} bytes a picture\n", name, hello.eye_width,
		                                      hello.eye_height, hello.bits_per_pixel, hello.picture_bytes));
		std::atomic_bool there {true};
		bool             pause = false;
		std::thread      listener([&] {
            g.link->Listen([](const Link::State& s) {
                GotState(s);
                FeedHeadsetMenu();
            });
            there = false;
        });
		std::optional<SoundSender> sound;
		if (hello.sound != 0) {
			sound.emplace();
		}
		uint64_t      sent = 0, number = 0;
		std::optional<ShakeSender> shake;
		shake.emplace();
		if (OpenXrOverlayAllowed()) {
			std::lock_guard lock(g.overlay_mutex);
			g.overlay      = std::make_shared<HeadsetOverlay>(*g.graphics, *g.link);
			g.overlay_open = true;
		}
		float    sum = 0.0f, most = 0.0f;
		while (there && g.link_open) {
			bool too_small = false;
			{
				std::lock_guard lock(g.mutex);
				too_small = g.wanted.width != 0;
			}
			if (too_small) {
				const bool  made = LinkImages(slots);
				std::string was;
				{
					std::lock_guard lock(g.input_mutex);
					was = std::exchange(g.link_why, made ? "" : "No GPU or memory for the pictures");
				}
				if (made != was.empty()) { // not as before
					g_link_revision++;
				}
				if (!made) {
					if (was.empty()) { // (once: the app comes again and again)
						Log::WriteToConsoleAndLog("headset link: nothing to code the title's pictures with, or no memory for them; tried again every 5 s\n");
					}
					pause = true;
					break;
				}
			}
			if (sound) { // (a title that asks is told headphones)
				const bool worn = OpenXrHeadsetState() == HeadsetState::Worn;
				if (worn != Audio::Headphones::g_headset) {
					Audio::Headphones::SetHeadset(worn);
				}
			}
			if (std::strcmp(hello.name, "test") != 0) { // (a made-up headset's are not kept)
				KeepLenses();
			}
			ShakeSender::Look();
			FeedHeadsetMenu();
			const bool ready = g.link->WaitReceived(number);
			bool       blank = false;
			if (ready) {
				std::lock_guard lock(g.mutex);
				blank = std::exchange(g.blank, false);
			}
			if (blank) {
				Link::Picture nothing;
				nothing.number = ++number;
				if (!g.link->Send(0, nothing, {}, 0)) {
					break;
				}
				continue;
			}
			const int index = ready ? HoldLatest(sent) : -1;
			if (index < 0) {
				continue;
			}
			const auto&   slot = g.staging[index];
			const auto&   h    = slot.head;
			const auto&   o    = slot.optics;
			Link::Picture picture;
			picture.number = ++number;
			picture.state  = slot.state;
			picture.head   = {h.valid ? 1u : 0u, {h.orientation[0], h.orientation[1], h.orientation[2], h.orientation[3]}, {h.position[0], h.position[1], h.position[2]}};
			picture.optics = {o.out, o.in, o.top, o.bottom, o.eye_offset_m};
			(slot.flat ? picture.flat_width : picture.eye_width)   = slot.flat ? slot.width : slot.width / 2;
			(slot.flat ? picture.flat_height : picture.eye_height) = slot.height;
			std::vector<uint16_t> tables;
			if (slot.tables != nullptr && !slot.flat) {
				tables          = LinkTables(*slot.tables);
				picture.columns = static_cast<uint32_t>(slot.tables->columns[0].size());
				picture.rows    = static_cast<uint32_t>(slot.tables->rows[0].size());
			}
			const auto bytes = static_cast<uint32_t>(std::min<double>(hello.picture_bytes, static_cast<double>(slot.width) * slot.height * hello.bits_per_pixel / 8.0)) & ~3u;
			const bool ok  = WaitForTick(slot.tick) && g.link->Send(index, picture, tables, slot.width != 0 ? std::max(bytes, 16384u) : 0u);
			sent           = slot.tick;
			sum += picture.encode_ms;
			most = std::max(most, picture.encode_ms);
			if (number % 3600 == 0) {
				LOGF("headset link: %llu pictures sent, coding takes %.2f ms on average, %.2f at most\n", static_cast<unsigned long long>(number),
				     static_cast<double>(sum / 3600.0f), static_cast<double>(most));
				sum = most = 0.0f;
			}
			std::lock_guard lock(g.mutex);
			g.held = -1;
			if (!ok) {
				break;
			}
		}
		g.link->Hang();
		if (const auto overlay = [] {
			    std::lock_guard lock(g.overlay_mutex);
			    g.overlay_open = false;
			    return std::exchange(g.overlay, nullptr);
		    }();
		    overlay != nullptr) {
			overlay->Stop();
		}
		sound.reset();
		shake.reset();
		listener.join();
		{
			std::scoped_lock lock(g.mutex, g.input_mutex);
			g.running = false;
			g.worn    = false;
			g.come_back = {};
			g.input[0] = {};
			g.input[1] = {};
			Controller::g_headset_vibration_port.store(false, std::memory_order_relaxed);
			g.head    = {};
			g.gaze    = {};
			g.shake   = {}; // (an app that comes back must not shake with what the title set before)
			g.wanted  = {};
		}
		g_link_revision++;
		FeedHeadsetMenu(); // (lets go of everything)
		Log::WriteToConsoleAndLog(fmt::format("headset link: the app is gone after {} pictures\n", number));
		// The codec and its images are only there for an app. (`running` is off: nothing is recorded into them.) When the GPU does not get through what was
		// recorded they stay, for the next app or the end.
		if (LinkImagesAtRest()) {
			g.link->Close(slots);
		}
		for (int i = 0; i < 50 && pause && g.link_open; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	}
}

LinkPort AskedLink() {
	return LinkPortFrom(std::getenv("KYTY_VR_LINK"));
}

// KYTY_VR_VIRTUAL=1 (test): --vr alone is a worn headset that nobody has, with player 1's pad as its controllers and the eyes in the window.
bool VirtualHeadset() {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_VIRTUAL");
		return e != nullptr && std::strcmp(e, "1") == 0;
	}();
	return on;
}

} // namespace

// KYTY_VR_OVERLAY=0 (with KytyLink KYTY_KYTYLINK_MENU=0 as well): Kyty's menu stays on the TV, and with the pads of this machine.
bool OpenXrOverlayAllowed() {
	static const bool on = [] {
		const char* e = std::getenv("KYTY_VR_OVERLAY");
		return (e == nullptr || std::strcmp(e, "0") != 0) && (!Libs::Link::On() || Libs::Link::Asked().menu);
	}();
	return on;
}

void OpenXrInit() {
	if (!Config::VrEnabled() || Libs::Link::On() || AskedLink().asked) { // (an app's headset, then)
		return;
	}
	if (const char* env = std::getenv("KYTY_OPENXR");
	    env != nullptr && std::strcmp(env, "0") == 0) {
		return;
	}
	uint32_t known = 0;
	xrEnumerateInstanceExtensionProperties(nullptr, 0, &known, nullptr);
	std::vector<XrExtensionProperties> offered(known, {XR_TYPE_EXTENSION_PROPERTIES});
	xrEnumerateInstanceExtensionProperties(nullptr, known, &known, offered.data());
	g.gaze_extension = std::any_of(offered.begin(), offered.end(), [](const auto& e) {
		return std::strcmp(e.extensionName, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME) == 0;
	});
	const char*          extensions[] = {XR_KHR_VULKAN_ENABLE_EXTENSION_NAME, XR_EXT_EYE_GAZE_INTERACTION_EXTENSION_NAME};
	XrInstanceCreateInfo info {XR_TYPE_INSTANCE_CREATE_INFO};
	std::strcpy(info.applicationInfo.applicationName, "KytyPS5");
	std::strcpy(info.applicationInfo.engineName, "Kyty");
	info.applicationInfo.apiVersion = XR_API_VERSION_1_0;
	info.enabledExtensionCount      = g.gaze_extension ? 2 : 1;
	info.enabledExtensionNames      = extensions;
	if (XR_FAILED(xrCreateInstance(&info, &g.instance))) {
		DestroyInstance("no runtime available");
		return;
	}
	XrSystemGetInfo system {XR_TYPE_SYSTEM_GET_INFO};
	system.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
	if (XR_FAILED(xrGetSystem(g.instance, &system, &g.system))) {
		DestroyInstance("no headset available");
		return;
	}
	PFN_xrGetVulkanGraphicsRequirementsKHR get_requirements = nullptr;
	PFN_xrGetVulkanInstanceExtensionsKHR   get_extensions[2] {};
	xrGetInstanceProcAddr(g.instance, "xrGetVulkanGraphicsRequirementsKHR",
	                      reinterpret_cast<PFN_xrVoidFunction*>(&get_requirements));
	xrGetInstanceProcAddr(g.instance, "xrGetVulkanInstanceExtensionsKHR",
	                      reinterpret_cast<PFN_xrVoidFunction*>(&get_extensions[0]));
	// Both queries share one signature.
	xrGetInstanceProcAddr(g.instance, "xrGetVulkanDeviceExtensionsKHR",
	                      reinterpret_cast<PFN_xrVoidFunction*>(&get_extensions[1]));
	xrGetInstanceProcAddr(g.instance, "xrGetVulkanGraphicsDeviceKHR",
	                      reinterpret_cast<PFN_xrVoidFunction*>(&g.get_graphics_device));
	XrGraphicsRequirementsVulkanKHR requirements {XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN_KHR};
	if (get_requirements == nullptr || get_extensions[0] == nullptr ||
	    get_extensions[1] == nullptr || g.get_graphics_device == nullptr ||
	    XR_FAILED(get_requirements(g.instance, g.system, &requirements))) {
		DestroyInstance("the runtime does not support XR_KHR_vulkan_enable");
		return;
	}
	for (int i = 0; i < 2; i++) {
		uint32_t size = 0;
		get_extensions[i](g.instance, g.system, 0, &size, nullptr);
		std::string names(size, '\0');
		get_extensions[i](g.instance, g.system, size, &size, names.data());
		g.extensions[i] = Common::Split(names.c_str(), ' ');
	}
	XrViewConfigurationView views[2] {{XR_TYPE_VIEW_CONFIGURATION_VIEW},
	                                  {XR_TYPE_VIEW_CONFIGURATION_VIEW}};
	uint32_t                count = 0;
	xrEnumerateViewConfigurationViews(g.instance, g.system,
	                                  XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO, 2, &count, views);
	g.eye = {views[0].recommendedImageRectWidth, views[0].recommendedImageRectHeight};
	XrSystemProperties properties {XR_TYPE_SYSTEM_PROPERTIES};
	xrGetSystemProperties(g.instance, g.system, &properties);
	Log::WriteToConsoleAndLog(fmt::format("OpenXR: headset '{}' ready\n", properties.systemName));
}

void OpenXrAppendExtensions(std::vector<const char*>&                   out,
                            const std::vector<vk::ExtensionProperties>& available, bool device) {
	if (g.instance == XR_NULL_HANDLE) {
		return;
	}
	for (const auto& name: g.extensions[device ? 1 : 0]) {
		const auto same = [&](const char* other) { return name == other; };
		if (std::any_of(available.begin(), available.end(),
		                [&](const auto& extension) { return same(extension.extensionName); }) &&
		    std::none_of(out.begin(), out.end(), same)) {
			out.push_back(name.c_str());
		}
	}
}

bool OpenXrPhysicalDevice(vk::Instance instance, vk::PhysicalDevice& out) {
	VkPhysicalDevice device = VK_NULL_HANDLE;
	if (g.instance == XR_NULL_HANDLE ||
	    XR_FAILED(g.get_graphics_device(g.instance, g.system, static_cast<VkInstance>(instance),
	                                    &device))) {
		return false;
	}
	out = vk::PhysicalDevice(device);
	return true;
}

void OpenXrStartSession(GraphicContext& graphics) {
	if (Libs::Link::On()) {
		return; // (window/vulkanWindow.cpp starts it, for every title)
	}
	if (const auto [asked, port] = AskedLink(); Config::VrEnabled() && asked) {
		std::string why = fmt::format("KYTY_VR_LINK={} is no port", std::getenv("KYTY_VR_LINK"));
		if (port != 0) {
			g.link = Link::Host::Open(graphics, port, why);
		}
		g_link_revision++;
		if (g.link == nullptr) {
			Log::WriteToConsoleAndLog(fmt::format("headset link: off: {}\n", why));
			std::lock_guard lock(g.input_mutex);
			g.link_why = why;
			return;
		}
		Log::WriteToConsoleAndLog(fmt::format("headset link: waiting for a headset app on 127.0.0.1:{}\n", port));
		g.graphics  = &graphics;
		g.link_open = true;
		g.thread    = std::thread(LinkMain);
		return;
	}
	if (g.instance == XR_NULL_HANDLE) {
		return;
	}
	// The runtime must be asked for its GPU before a session is created.
	vk::PhysicalDevice required;
	if (!OpenXrPhysicalDevice(graphics.instance, required) ||
	    required != graphics.physical_device) {
		DestroyInstance("the headset runs on another GPU; select it with --gpu-index");
		return;
	}
	g.graphics = &graphics;
	XrGraphicsBindingVulkanKHR binding {XR_TYPE_GRAPHICS_BINDING_VULKAN_KHR};
	binding.instance         = static_cast<VkInstance>(graphics.instance);
	binding.physicalDevice   = static_cast<VkPhysicalDevice>(graphics.physical_device);
	binding.device           = static_cast<VkDevice>(graphics.device);
	binding.queueFamilyIndex = graphics.queue_family;
	binding.queueIndex       = 0;
	XrSessionCreateInfo info {XR_TYPE_SESSION_CREATE_INFO};
	info.next     = &binding;
	info.systemId = g.system;
	XrReferenceSpaceCreateInfo space {XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
	space.poseInReferenceSpace = {{0, 0, 0, 1}, {0, 0, 0}};
	const auto reference       = [&](XrReferenceSpaceType type, XrSpace& out) {
		space.referenceSpaceType = type;
		return Ok(xrCreateReferenceSpace(g.session, &space, &out), "xrCreateReferenceSpace");
	};
	if (!Ok(xrCreateSession(g.instance, &info, &g.session), "xrCreateSession") ||
	    !reference(XR_REFERENCE_SPACE_TYPE_VIEW, g.view_space) ||
	    !reference(XR_REFERENCE_SPACE_TYPE_LOCAL, g.local_space) || !CreateSwapchain()) {
		DestroyInstance("the headset session could not be created");
		return;
	}
	if (!reference(XR_REFERENCE_SPACE_TYPE_STAGE, g.stage_space)) {
		g.stage_space = XR_NULL_HANDLE;
	}
	if (!CreateInput()) {
		g.action_set = XR_NULL_HANDLE;
	}
	vk::CommandPoolCreateInfo pool {};
	pool.queueFamilyIndex = graphics.queue_family;
	pool.flags            = vk::CommandPoolCreateFlagBits::eResetCommandBuffer;
	(void)graphics.device.createCommandPool(&pool, nullptr, &g.pool);
	vk::CommandBufferAllocateInfo allocate {};
	allocate.commandPool        = g.pool;
	allocate.level              = vk::CommandBufferLevel::ePrimary;
	allocate.commandBufferCount = 1;
	(void)graphics.device.allocateCommandBuffers(&allocate, &g.command);
	vk::FenceCreateInfo fence {};
	(void)graphics.device.createFence(&fence, nullptr, &g.fence);

	g.running = true;
	g.thread  = std::thread(ThreadMain);
}

void OpenXrShutdown() {
	if (g.link != nullptr) {
		g.link_open = false;
		g.running   = false;
		g.link->Hang();
		g.queued.notify_all();
		g.thread.join();
		{
			Common::LockGuard queue_lock(g.graphics->queue_mutex);
			(void)g.graphics->device.waitIdle();
		}
		g.link->Close({&g.staging[0].image, &g.staging[1].image, &g.staging[2].image});
		g.link.reset();
		g.graphics = nullptr;
		return;
	}
	g.running = false;
	if (g.thread.joinable()) {
		g.thread.join();
	}
	DestroyInstance(nullptr);
	if (g.graphics == nullptr) {
		return;
	}
	{
		Common::LockGuard queue_lock(g.graphics->queue_mutex);
		(void)g.graphics->device.waitIdle();
	}
	for (auto& slot: g.staging) {
		if (slot.image.image != nullptr) {
			g.graphics->DeleteImage(slot.image);
		}
	}
	g.graphics->device.destroyFence(g.fence, nullptr);
	g.graphics->device.destroyCommandPool(g.pool, nullptr);
	g.graphics = nullptr;
}

HeadReading OpenXrReadHead() {
	std::lock_guard   lock(g.input_mutex);
	const HeadReading reading {g.running ? g.head : VrPose {}, g.optics, g.state};
	if (reading.pose.valid) {
		g.last_read = reading;
	}
	return reading;
}

HeadsetShared& Shared() {
	return g;
}

uint64_t HeadsetNowMs() {
	return NowMs();
}

bool HeadsetWorn() {
	std::lock_guard lock(g.input_mutex);
	return g.running && g.worn && HeadsetTalksLocked();
}

DrawnFor TakeDrawnFor() {
	DrawnFor out;
	{
		std::lock_guard lock(g.input_mutex);
		out.reading = ShownFor(g.picture_head, g.last_read, g.picture_drawn);
	}
	out.tables = std::exchange(g.picture_tables, nullptr);
	g.picture_head.reset();
	g.picture_drawn.reset();
	return out;
}

uint32_t OpenXrRecentred() {
	std::lock_guard lock(g.input_mutex);
	return g.recentred;
}

void OpenXrPictureHead(const std::optional<HeadReading>& head, const std::optional<FieldOfView>& drawn, std::shared_ptr<const Hmd2::SpreadTables> tables) {
	g.picture_head   = head;
	g.picture_drawn  = drawn;
	g.picture_tables = std::move(tables);
}

bool OpenXrVibrates() {
	return IsAnApps();
}

void OpenXrVibrateHand(int hand, float strength) {
	std::lock_guard lock(g.input_mutex);
	g.shake.Motor(hand, strength, NowMs());
}

void OpenXrVibrateSound(const HandTouch& left, const HandTouch& right) {
	{
		std::lock_guard lock(g.input_mutex);
		g.shake.Sound(left, right, NowMs());
	}
	g.shaken = true;
	g.shaken.notify_one();
	Libs::Link::Shaken();
}

static std::atomic_bool g_switched_on {true};

void OpenXrSwitch(bool on) {
	if (g_switched_on.exchange(on) != on) {
		Log::WriteToConsoleAndLog(fmt::format("headset: switched {}\n", on ? "on" : "off"));
		if (!on) {
			OpenXrShowNothing();
		}
	}
}

bool OpenXrSwitchedOn() {
	return g_switched_on;
}

std::shared_ptr<HeadsetOverlay> OpenXrOverlay() {
	if (Libs::Link::On()) {
		return Libs::Link::Overlay();
	}
	if (!g.overlay_open || !g_switched_on) {
		return nullptr;
	}
	std::lock_guard lock(g.overlay_mutex);
	return g.overlay;
}

bool OpenXrConnected() {
	return g.running;
}

HeadsetState OpenXrHeadsetState() {
	if (!Config::VrEnabled() || !g_switched_on) {
		return HeadsetState::Absent;
	}
	if (!IsAnApps()) {
		// A runtime here, which does not say whether its headset is worn. Without one, and with a link that could not start, nobody has a headset.
		return g.running || (!AskedLink().asked && VirtualHeadset()) ? HeadsetState::Worn : HeadsetState::Absent;
	}
	if (!g.running) {
		return HeadsetState::Absent;
	}
	std::lock_guard lock(g.input_mutex);
	return g.worn && HeadsetTalksLocked() ? HeadsetState::Worn : HeadsetState::NotWorn;
}

LinkStatus OpenXrLinkStatus() {
	if (Libs::Link::On()) {
		return Libs::Link::Status();
	}
	if (!Config::VrEnabled() || !AskedLink().asked) {
		return {};
	}
	std::lock_guard lock(g.input_mutex);
	if (g.link == nullptr || !g.link_why.empty()) {
		return {LinkStatus::Kind::NotRunning, g.link_why};
	}
	return g.running ? LinkStatus {LinkStatus::Kind::Connected, g.link_app} : LinkStatus {LinkStatus::Kind::Ready, {}};
}

bool OpenXrSpreadsOut() {
	return IsAnApps();
}

// KYTY_VR_TEST_GAZE
static VrGaze TestGaze() {
	static const std::string value = [] {
		const char* e = std::getenv("KYTY_VR_TEST_GAZE");
		return std::string(e != nullptr ? e : "");
	}();
	float x = 0.0f, y = 0.0f;
	if (value == "sweep") {
		const double t = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
		x              = 0.6f * static_cast<float>(std::cos(t * 6.2831853 / 12.0));
		y              = 0.6f * static_cast<float>(std::sin(t * 6.2831853 / 12.0));
	} else if (value.empty() || std::sscanf(value.c_str(), "%f,%f", &x, &y) != 2) {
		return {};
	}
	const float length = std::sqrt(x * x + y * y + 1.0f);
	return {true, {x / length, y / length, -1.0f / length}};
}

vk::Extent2D OpenXrEyeSize() {
	return g.running && !IsAnApps() ? g.eye : vk::Extent2D {};
}

VrGaze OpenXrGetGaze() {
	if (const auto test = TestGaze(); test.valid) {
		return test;
	}
	if (!g.running) {
		return {};
	}
	std::lock_guard lock(g.input_mutex);
	return g.gaze;
}

static std::string LensesPath() {
	const char* config = std::getenv("XDG_CONFIG_HOME");
	const char* home   = std::getenv("HOME");
	return (config != nullptr && config[0] != '\0' ? std::string(config) : std::string(home != nullptr ? home : ".") + "/.config") + "/KytyPS5-Native/headset-lenses";
}

static void LoadLenses() {
	const auto lenses = LensFile(LensesPath()).Load();
	if (!lenses) {
		return;
	}
	const auto&     o = *lenses;
	std::lock_guard lock(g.input_mutex);
	if (g.state_ms == 0) { // (else the headset itself has said them)
		g.optics = o;
		std::fprintf(stderr, "headset link: the lenses of the last headset: %.3f out, %.3f in, %.3f up, %.3f down, %.1f mm apart\n", o.out, o.in, o.top, o.bottom, o.eye_offset_m * 2000.0f);
	}
}

void KeepLenses() {
	VrOptics now;
	{
		std::lock_guard lock(g.input_mutex);
		now = g.optics;
	}
	static LensFile file(LensesPath()); // (the link's thread only)
	file.Keep(now, NowMs());
}

VrOptics OpenXrGetOptics() {
	if (Config::VrEnabled() && (Libs::Link::On() || AskedLink().asked)) {
		static std::once_flag once;
		std::call_once(once, LoadLenses);
	}
	std::lock_guard lock(g.input_mutex);
	return g.optics;
}

VrPose OpenXrGetOriginInStage() {
	if (!g.running) {
		return {};
	}
	std::lock_guard lock(g.input_mutex);
	return g.origin_in_stage;
}

VrControllerInput OpenXrGetController(int hand) {
	if (!g.running) {
		return {};
	}
	std::lock_guard lock(g.input_mutex);
	return HeadsetTalksLocked() ? g.input[hand] : VrControllerInput {};
}

// The next picture for the headset thread; without a source it is black.
static void QueuePicture(CommandBuffer& command, const VulkanImage* source, bool flat) {
	if (!g.running) {
		return;
	}
	std::lock_guard lock(g.mutex);
	if (!g.running) { // (the link's app may have gone in between)
		return;
	}
	const auto [reading, tables] = TakeDrawnFor();
	if (g.link != nullptr) {
		// The image has to hold the title's picture as it is.
		const vk::Extent2D need  = source != nullptr ? vk::Extent2D {(source->extent.width + 3u) & ~3u, (source->extent.height + 1u) & ~1u} : vk::Extent2D {256, 256};
		const auto&        first = g.staging[0].image;
		if (need.width > 2 * Link::MAX_EYE_SIZE || need.height > Link::MAX_EYE_SIZE) {
			return;
		}
		if (g.wanted.width != 0 || first.image == nullptr || first.extent.width < need.width || first.extent.height < need.height) {
			g.wanted = {std::max(g.wanted.width, need.width), std::max(g.wanted.height, need.height)};
			g.queued.notify_all();
			return; // (this picture is not sent; the next ones are, once there are images)
		}
	}
	int index = 0;
	while (index == g.held || index == g.latest) {
		index++;
	}
	auto&      slot       = g.staging[index];
	const auto vk_command = command.Handle();
	const VrOptics optics = reading.optics;
	slot.optics           = optics;
	slot.head             = reading.pose;
	slot.state            = reading.state;
	Barrier(vk_command, slot.image.image, vk::ImageLayout::eUndefined,
	        vk::ImageLayout::eTransferDstOptimal, 1, TRANSFER, TRANSFER_WRITE);
	if (source == nullptr || flat || g.link != nullptr) {
		vk::ClearColorValue black {};
		black.float32[3] = 1.0f;
		const vk::ImageSubresourceRange whole {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		vk_command.clearColorImage(slot.image.image, vk::ImageLayout::eTransferDstOptimal, &black, 1, &whole);
		Barrier(vk_command, slot.image.image, vk::ImageLayout::eTransferDstOptimal,
		        vk::ImageLayout::eTransferDstOptimal, 1, TRANSFER_WRITE, TRANSFER_WRITE);
	}
	slot.flat   = flat || source == nullptr;
	slot.width  = source != nullptr ? source->extent.width : 0; // 0: black
	slot.height = source != nullptr ? source->extent.height : 0;
	slot.tables = tables;
	if (source != nullptr) {
		vk::ImageBlit blit {};
		blit.srcSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		blit.srcOffsets[1]  = vk::Offset3D {static_cast<int32_t>(source->extent.width),
		                                    static_cast<int32_t>(source->extent.height), 1};
		blit.dstSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1};
		blit.dstOffsets[1]  = vk::Offset3D {static_cast<int32_t>(slot.image.extent.width),
		                                    static_cast<int32_t>(slot.image.extent.height), 1};
		std::array<vk::ImageBlit, 2> blits {blit, blit};
		const EyeTangents            fov {optics.out, optics.in, optics.top, optics.bottom};
		if (g.link != nullptr) {
			blits[0].dstOffsets[1] = blits[0].srcOffsets[1]; // pixel for pixel
		}
		for (int eye = 0; flat && g.link == nullptr && eye < 2; eye++) {
			const auto r = FlatPictureRect(eye, source->extent.width, source->extent.height, slot.image.extent.width / 2,
			                               slot.image.extent.height, fov, optics.eye_offset_m);
			blits[eye].dstOffsets[0] = vk::Offset3D {r.x0, r.y0, 0};
			blits[eye].dstOffsets[1] = vk::Offset3D {r.x1, r.y1, 1};
		}
		vk_command.blitImage(source->image, vk::ImageLayout::eTransferSrcOptimal, slot.image.image,
		                     vk::ImageLayout::eTransferDstOptimal, flat && g.link == nullptr ? 2 : 1, blits.data(), vk::Filter::eLinear);
	}
	if (g.link != nullptr) { // handed over to the codec's device
		vk::ImageMemoryBarrier2 give {};
		give.srcStageMask        = TRANSFER_WRITE.stage;
		give.srcAccessMask       = TRANSFER_WRITE.access;
		give.oldLayout           = vk::ImageLayout::eTransferDstOptimal;
		give.newLayout           = vk::ImageLayout::eGeneral;
		give.srcQueueFamilyIndex = g.graphics->queue_family;
		give.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
		give.image               = slot.image.image;
		give.subresourceRange    = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1};
		vk::DependencyInfo dependency {};
		dependency.imageMemoryBarrierCount = 1;
		dependency.pImageMemoryBarriers    = &give;
		vk_command.pipelineBarrier2(dependency);
	} else {
		Barrier(vk_command, slot.image.image, vk::ImageLayout::eTransferDstOptimal,
		        vk::ImageLayout::eTransferSrcOptimal, 1, TRANSFER_WRITE, TRANSFER_READ);
	}
	auto& scheduler = command.GetContext().GetCommandScheduler();
	slot.tick       = scheduler.CurrentTick();
	g.semaphore     = &scheduler.GetMasterSemaphore();
	g.latest        = index;
	g.queued.notify_all();
}

void OpenXrQueueEyeSource(CommandBuffer& command, const VulkanImage& source, bool flat) {
	QueuePicture(command, &source, flat);
}

void OpenXrShowNothing() {
	Libs::Link::NoEyes();
	if (g.link == nullptr) {
		return;
	}
	{
		std::lock_guard lock(g.mutex);
		g.latest = -1; // (what is queued already is not sent any more)
		g.blank  = true;
	}
	g.queued.notify_all();
}

void OpenXrQueueBlack(CommandBuffer& command) {
	if (Libs::Link::On()) {
		Libs::Link::Eyes(command, nullptr, false);
		return;
	}
	QueuePicture(command, nullptr, false);
}

} // namespace Libs::Vr
