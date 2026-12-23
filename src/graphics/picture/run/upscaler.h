// The upscaler that runs or starts: which network, the room for it, the images it is laid out for, its start and its stop.
#pragma once

#include <cstdint>
#include <string>

#include "graphics/native_gpu/nativeUpscaler.h"
#include "graphics/picture/memory/room.h"
#include "graphics/picture/run/state.h"
#include "graphics/picture/upscale/helperProcess.h"
#include "graphics/picture/upscale/sessionState.h"

namespace NativeUpscaler {

const Upscale::HelperPaths& HlxPaths();
Upscale::TierNote& HlxTier();
std::string HlxTierNote();
void StartWorker();
void RequestHlxStop();
void FitMisfit(bool output, uint32_t w, uint32_t h, uint32_t have_w, uint32_t have_h);
bool HlxFullMissing();
Upscale::Network ChosenNetwork();
bool EnsureControl(); // (false: no memory for the control page)
bool InitDevice(const Snapshot& s);
void ImagesGone();
void PoolTakeSoon();
long NeedMiB(UpscalerKind up, int render_h, int output_h);
Memory::Room RoomFor(UpscalerKind up, int render_h, int output_h, long given_back, const char* where);
bool MakeRoom(const Snapshot& s);

} // namespace NativeUpscaler
