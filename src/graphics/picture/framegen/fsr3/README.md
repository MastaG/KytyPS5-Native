# The FSR 3 frame generator

A backend of frame generation: it makes frames between two of the game's with AMD FidelityFX, on the presenter's Vulkan queue. Unlike the rest of
`picture/` it needs Vulkan and FidelityFX, so CMake compiles it only into the emulator with `KYTY_NATIVE_UPSCALER`.
The presenter makes it with `FrameGen::NewGenerator` (`presentation/window/frameGen.cpp`), which also fills in what it needs from outside (`front.h`).

| File | Holds |
|---|---|
| `generator` | what the presenter calls: fixed 2x and dynamic; when the history starts over |
| `front.h`, `settings.h` | what comes from outside: the guides, facts of the game, whom to tell; the switches (`control/fsr3Settings` reads them) |
| `importedGuides`, `heldGuides.h` | the buffer the game's depth and motion come in; which sets the GPU still reads |
| `frameInputs` | the images copied out of it, optical flow's small copy, the frames without their HUD |
| `motionCheck`, `fgMvCheck.comp` | the game's motion vectors held against the pictures |
| `fidelityFx`, `ffxVulkanCalls.cpp` | FidelityFX's contexts and calls; its way to the emulator's Vulkan functions |
| `workingSize` | generating at a smaller size than the frames have |
| `frameDump` | frames on disk, to look at |
| `images`, `report` | images and barriers; the log line, and how a failure ends the generator |

Without Vulkan, tested in `tests/picture/fsr3*Tests.cpp`: `generatorRules.h`, `motionCheckRules.h`, `heldGuides.h`, `dumpFormat`.
