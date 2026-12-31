# Where this FidelityFX comes from

AMD's FidelityFX SDK, MIT licence (LICENSE.txt): the frame interpolation, optical flow and FSR 3 upscaler effects and the Vulkan backend of SDK
1.1.4, native code built with Kyty; no DLL. The effects have the changes AMD made up to FSR 3.1.6 (SDK 2.4.0, tag `v2.4.0`, 2026-10-28), taken over
on 2026-12-29 by a three-way merge of the shader headers (1.1.4, ours, 2.4.0). The backend and the structure of the C++ stay those of 1.1.4: from
2.0 on the SDK is built around its DLLs and HLSL, and the GLSL these shaders are compiled from is no longer in it.

| Change of the SDK since 1.1.4 | Here |
|---|---|
| Frame interpolation: the inpainting weight in an image of its own (in the HLSL of 1.1.4 already), not in the output's alpha | Taken for 10-bit pictures, whose alpha has 2 bits (`KYTY_FFX_FRAMEINTERPOLATION_FILL_IMAGE`). An 8-bit alpha holds the same 256 steps, so there it is off unless asked for |
| Upscaler: RCAS gives no negative values (3.1.5) | Taken (`fsr1/ffx_fsr1.h`) |
| Upscaler: the FP16 read of the history takes the size of the frame before | Taken |
| Frame interpolation: the picture's rectangle told from the interpolated one | Taken by name; the SDK sets both alike, and Kyty's is always the whole picture |
| Frame interpolation: the vector fields cleared by four jobs in place of the setup pass | Not taken: the setup pass clears them here, with the same result |
| Transitions before the first use of images that share memory | Not taken: the backend tracks each image's state, and none share memory |
| Memory queries, debug checks, Xbox and DirectX paths, resource descriptions moved | Not taken: no effect on the picture |

Optical flow has no change that does anything. Kyty's own changes are marked `kyty` in the sources.
