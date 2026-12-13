# MAKO Frame Generation test path (Linux / BC-250)

This is an opt-in integration test. It uses MAKO Renderer as a Vulkan layer around the Kyty process; it does not link MAKO's private runtime into Kyty or reuse Kyty's FSR3 depth/motion-vector buffers.

## Requirements

- A working MAKO Renderer installation, including `mako-launch`, its Vulkan layer, MAKO FG runtime, and model package.
- 64-bit x86 Linux. The BC-250 host runs x86_64 userspace.
- A Vulkan driver exposing `VK_KHR_push_descriptor`, `VK_KHR_external_memory_fd`, `VK_KHR_external_semaphore_fd`, and timeline semaphores.
- A MAKO profile that matches the Kyty executable and has Frame Generation provisioned and enabled.

MAKO's standalone Linux requirements and image-sharing API are documented in [MAKO's Linux FG guide](https://github.com/eugeniosegala/MAKO/blob/main/engine/docs/mako-fg/LINUX.md). This Kyty test uses MAKO's supported `mako-launch` layer path instead of implementing a second Vulkan device and external-image bridge inside Kyty.

## Configure MAKO

Create a profile in MAKO Renderer Configuration. Its **Matched Processes** entry must match the actual Kyty executable basename/path used on your system. Enable Frame Generation and select the MAKO FG model. The equivalent minimal profile fields are:

```toml
[[profile]]
name = "Kyty BC-250"
active_in = ["kytyps5-native"]
frame_generation_provisioned = true
frame_generation_enabled = true
multiplier = 2
```

Adjust `active_in` to the executable that Kyty actually launches (for example, an AppImage-mounted executable may have a different basename). MAKO's `MAKO_PROFILE` environment variable selects a profile by its exact name and overrides automatic process matching.

## Enable for one game

Add these entries to that game's Kyty environment file (the same per-title environment file used for other `KYTY_*` settings):

```sh
KYTY_MAKO_FG=1
KYTY_MAKO_PROFILE="Kyty BC-250"
```

Alternatively, set `KYTY_MAKO_LAUNCH=/absolute/path/to/mako-launch` if `mako-launch` is not on PATH. The runner then:

1. Starts the emulator through `mako-launch -- <Kyty executable> ...`.
2. Sets `MAKO_PROFILE` when `KYTY_MAKO_PROFILE` is supplied.
3. Forces `KYTY_FRAMEGEN=off` for that process, preventing native Kyty FSR3 and MAKO FG from stacking.
4. Leaves all ordinary launches unchanged when `KYTY_MAKO_FG` is unset or not `1`.

If MAKO's launcher is missing, the requested MAKO launch fails with exit code 127 rather than silently launching without frame generation.

## Preflight

Run the repository helper before testing:

```sh
bash tools/kytyps5-native/kyty-mako-fg-check.sh
```

Then launch a supported title and inspect MAKO's overlay/log to confirm that the expected Kyty profile and MAKO FG model were activated. Compare real FPS, output FPS, GPU load, frame pacing, and memory use against the same scene with `KYTY_MAKO_FG` disabled.

## Scope and limitations

This first pass is a launcher/layer integration, not an in-process Kyty frame-generation backend. It has not been validated on BC-250 hardware in CI. MAKO only generates frames when its profile matches and the present/swapchain path is supported. If Kyty's Vulkan swapchain is not intercepted correctly, this path may launch without generated frames; verify MAKO's active-profile status rather than assuming that a successful process start means FG is active.

Do not enable another Vulkan frame-generation layer at the same time. MAKO documents competing frame-generation layers in one process as unsupported.
