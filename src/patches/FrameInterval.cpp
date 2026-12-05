// speed5_frame_interval. Inside a day RenderFrameIfNeeded draws a frame when more than
// CSettings+0x284 (1.0) * gGameSpeedRenderInterval[speed] seconds passed since the last one; at speed 5 that is 0.05 s.
// The main loop still draws a frame per frame of days, so a longer interval only thins the frames inside the long
// monthly tick. The table is read only by RenderFrameIfNeeded, so one value in .rdata is the whole patch.
#include <windows.h>

#include "Game.h"
#include "Log.h"
#include "patches/Patches.h"

namespace perf::patches {

void applyFrameInterval(float seconds) {
    float* slot = static_cast<float*>(game::rva(game::addr::RenderIntervalTable)) + 4;
    if (seconds <= 0.0f) {
        logf("patch speed5_frame_interval: off (the game's %.3f s)", *slot);
        return;
    }
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(float), PAGE_READWRITE, &old)) {
        logf("patch speed5_frame_interval: VirtualProtect failed (%lu)", GetLastError());
        return;
    }
    const float was = *slot;
    *slot = seconds;
    VirtualProtect(slot, sizeof(float), old, &old);
    logf("patch speed5_frame_interval: %.3f s (the game's %.3f s)", seconds, was);
}

} // namespace perf::patches
