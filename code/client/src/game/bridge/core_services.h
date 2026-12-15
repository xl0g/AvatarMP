#pragma once

#include <cstddef>
#include <cstdint>

// The game module (AvatarMPGame.dll: src/game, the live console, the test switches) and the client
// core (AvatarMPClient.dll: Framework, network, features, overlay, the save guard) are two DLLs so
// that the game module can be rebuilt and reloaded while the game runs (core/game_module.h).
//
// The core calls the game module's functions directly: it links them delay-loaded, so that the DLL
// can be unloaded and the next call loads the new one. The game module calls the core only through
// these services, handed over by Attach after each load; in particular every hook it makes goes
// through the core's MinHook, so that the core can take them all out before an unload.
namespace AvatarMP::Game {
    struct CoreServices {
        uint32_t version;
        const char *projectPath;
        void (*trace)(const char *text);
        void (*checkRecord)(const char *name, bool pass, float badness, const char *detail);
        void (*profileAdd)(int slot, int64_t ticks);
        void (*describeAddress)(const void *address, char *out, size_t size);
        void (*silencePersistence)(uintptr_t pc);
        void (*unsilencePersistence)(uintptr_t pc);
        // MinHook's, for the game module's hooks (an MH_STATUS). enableHook(nullptr): all of them.
        int (*createHook)(void *target, void *detour, void **original);
        int (*enableHook)(void *target);
        int (*disableHook)(void *target);
        int (*removeHook)(void *target);
        // Breadcrumbs, the guarded calls' __except filter and strict mode (core/crash.h).
        void (*crumb)(const char *tag, uintptr_t a, uintptr_t b);
        int (*exceptFilter)(void *exceptionPointers, const char *file, int line);
        void (*setStrictMode)(bool on);
        // The F6 web panel: -1 toggle, 0 hide, 1 show (Application::SetWebUi).
        void (*webUi)(int mode);
        // Version 4: the observer-side sync metrics (Features::Player::SyncProbe::Report), as text,
        // over the last `seconds`.
        void (*syncStats)(int seconds, char *out, size_t size);
    };
    // A module accepts a core from kCoreServicesMinVersion on and reads the later fields only when the
    // core's version has them.
    constexpr uint32_t kCoreServicesVersion    = 4;
    constexpr uint32_t kCoreServicesMinVersion = 3;

    // Exported by the game module. First call after each load, before any other.
    void Attach(const CoreServices *services);
    // Main thread, every frame: the test switches and the live console.
    void PollFrame();
    // The game module's address registry (sdk/patterns.h): its failure count, and their lines in
    // `out` (cut to `size`).
    int AddressFailures(char *out, size_t size);
} // namespace AvatarMP::Game

namespace AvatarMP::Core {
    // The core's sync metrics as text (the console's "sync stats"); false with a core before version 4.
    bool SyncStatsText(int seconds, char *out, size_t size);
} // namespace AvatarMP::Core
