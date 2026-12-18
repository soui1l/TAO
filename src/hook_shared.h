// Shared memory between TAO.exe and tao_hook.dll (inside the game). One block per game process.
// Frame handoff: a ring of kHookTex shared textures plus a shared GPU fence. The game copies frame n into texture
// n % kHookTex and signals the fence with n; TAO takes the newest frame the fence shows finished (checked on the CPU).
// The game stays less than kHookTex frames ahead of the last frame TAO took, so it never overwrites that one, and
// copies at most ~2x the recording rate. Nobody ever waits on the GPU for the other side. (A keyed mutex made the
// game's GPU wait for TAO's read: -20% 1% lows on a busy iGPU. Copying ahead is needed because a GPU-bound game's
// copy finishes 2-3 frames after it is queued.)
#pragma once
#include <windows.h>
#include <cstdint>
#include <cstdio>

constexpr uint32_t kHookVersion = 2;
constexpr int kHookTex = 6;  // 6 x 8 MB of VRAM at 1080p; 4 starved TAO (a GPU-bound game finishes its copies 2-3 frames late)

struct HookShared {
    uint32_t version;             // TAO: kHookVersion
    uint32_t want_fps;            // TAO: recording fps
    volatile LONG64 heartbeat;    // TAO: GetTickCount64() every tick; hook goes idle (and frees its texture) if > 3 s old
    volatile LONG state;          // hook: 0 not loaded, 1 hooked (waiting for a frame), 2 texture below is valid, -1 failed (see status)
    volatile LONG generation;     // hook: +1 every time the texture is (re)created (resize, new swap chain)
    uint64_t handle[kHookTex];    // hook: shared handles of the frame textures
    uint64_t fence;               // hook: shared fence (an NT handle valid in the game process: TAO duplicates it)
    uint32_t width, height, format;
    LUID adapter;                 // hook: GPU the game renders on (TAO must open the texture on the same one)
    volatile LONG64 frames;       // hook: last frame copied (frame n is in texture n % kHookTex, finished once the fence >= n)
    volatile LONG64 taken;        // TAO: last frame it took
    char status[160];             // hook: last status, copied into tao.log
    volatile LONG64 presents;     // hook: Present calls seen (diagnostics: 0 = the game's swap chain isn't hooked)
};

inline void HookMapName(wchar_t* buf, size_t n, DWORD pid) { swprintf(buf, n, L"Local\\TAO_Hook_%lu", (unsigned long)pid); }
