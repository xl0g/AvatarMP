#pragma once

#include <atomic>

namespace AvatarMP::Game {
    // Switches in the F8 window, to tell which remote-player feature misbehaves.
    inline std::atomic_bool gToggleWeapons {true};
    // Remote players moved the co-op way: their movement block handed to the game's receiver on our
    // server, their replica left to the game (docs/design/remote_players.md). Off: teleported 5 times
    // a second and placed every frame, as before 2026-11-20.
    inline std::atomic_bool gToggleNativeMove {true};
    // Their outfit changes sent as the game's own requests (docs/design/remote_players.md). Off: the
    // overrides written directly, as before 2026-11-20.
    inline std::atomic_bool gToggleLookRequests {true};
    inline std::atomic_bool gToggleLooks {true};    // body (gender, face) and outfit pieces
    // Items made in the character's own inventory (a copy since 2026-11-17 evening). Were off after a
    // crash on 2026-11-17 (inventory then shared with our own character); on again 2026-11-19:
    // without gear worn, outfit pieces (overrides of the gear's look) showed nothing.
    inline std::atomic_bool gToggleFeatures {true}; // hair, tattoos... (items)
    inline std::atomic_bool gToggleGear {true};     // gear pieces (items)
    // Remote riders, fallback: the old puppet mount, placed by hand on every client every frame, with
    // the client-side riding hack on the rider's replica (RemotePoseUpdate; the rider idled on the
    // saddle at best, docs/re/mounts_v4.md C). Off (default): the native way, the mount adapter of the
    // player feature (features/player/player_mount.h): the character gets an owned mount, the game's
    // mount-up request, and its player's riding block every tick (docs/re/clone_context_tick.md 4).
    inline std::atomic_bool gFallbackPuppetMounts {false};

    // The game module's own toggles, for the core (the variables above are the module's; the core
    // has copies of its own that nothing reads).
    enum class ToggleId { Weapons, NativeMove, LookRequests, Looks, Features, Gear, FallbackPuppetMounts };
    inline std::atomic_bool &ToggleOf(ToggleId id) {
        switch (id) {
        case ToggleId::Weapons: return gToggleWeapons;
        case ToggleId::NativeMove: return gToggleNativeMove;
        case ToggleId::LookRequests: return gToggleLookRequests;
        case ToggleId::Looks: return gToggleLooks;
        case ToggleId::Features: return gToggleFeatures;
        case ToggleId::Gear: return gToggleGear;
        default: return gFallbackPuppetMounts;
        }
    }
    // Exported by the game module (game/bridge/services_shim.cpp): ToggleOf there.
    std::atomic_bool &Toggle(ToggleId id);
} // namespace AvatarMP::Game
