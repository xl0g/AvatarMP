#include <utils/safe_win32.h>

#include "map_teleport.h"

#include "local_player.h"
#include "patterns.h"
#include "teleport.h"

#include "core/crash.h"
#include <MinHook.h>
#include "core/trace.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        // docs/re/map_marker.md
        constexpr uintptr_t kEntityMap      = 0x298; // client entity -> map component
        constexpr uintptr_t kMapWaypoint    = 0x20;  // float[3], valid byte at +0x2C
        constexpr uintptr_t kMapMarkers     = 0x38;  // entries (0x28 bytes, position at +0x18), u32 count at +0x40
        constexpr uintptr_t kClientModule   = 0x9ADB058;
        constexpr uintptr_t kRayFilter      = 0x8E06E30;
        constexpr float kCastFrom           = 2000.0f;
        constexpr int kWaitMs               = 20000;

        using RayCastDownFn = bool(__fastcall *)(void *query, const float *start, void *filter, void *result);

        uintptr_t gBase = 0;
        RayCastDownFn gRayCastDown = nullptr;
        bool gInitDone = false;

        enum class Phase { Idle, Requested, WaitGround };
        std::atomic<Phase> gPhase {Phase::Idle};
        std::chrono::steady_clock::time_point gDeadline;
        float gTarget[3] {};
        float gHint = NAN;

        std::mutex gPendingMutex;
        bool gPending = false;
        float gPendingPos[3] {};

        // What the player placed last, seen by hooks on the game's own setters (docs/re/map_marker.md):
        // AddCustomMarker(mc, pos, icon, color) and SetWaypointPosition(mc, pos).
        using AddMarker_t   = void(__fastcall *)(uintptr_t, const float *, uint8_t, uint8_t);
        using SetWaypoint_t = void(__fastcall *)(uintptr_t, const float *);
        AddMarker_t AddMarker_original     = nullptr;
        SetWaypoint_t SetWaypoint_original = nullptr;
        std::mutex gPlacedMutex;
        bool gPlaced = false;
        bool gPlacedWaypoint = false;
        float gPlacedPos[3] {};

        bool Copy3(const float *from, float *to) {
            __try {
                std::memcpy(to, from, 12);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void Placed(const float *pos, bool waypoint) {
            float p[3] {};
            if (!Copy3(pos, p)) {
                return;
            }
            {
                std::lock_guard lock(gPlacedMutex);
                std::memcpy(gPlacedPos, p, 12);
                gPlaced         = true;
                gPlacedWaypoint = waypoint;
            }
            Core::Trace("map teleport: %s placed at %.1f %.1f %.1f", waypoint ? "waypoint" : "marker", p[0], p[1], p[2]);
        }

        void __fastcall AddMarkerHook(uintptr_t mc, const float *pos, uint8_t icon, uint8_t color) {
            AddMarker_original(mc, pos, icon, color);
            if (pos) {
                Placed(pos, false);
            }
        }

        void __fastcall SetWaypointHook(uintptr_t mc, const float *pos) {
            SetWaypoint_original(mc, pos);
            if (pos && pos[0] < 30000.0f) {
                Placed(pos, true);
            }
        }

        template <typename T>
        void HookAt(const char *name, const char *pattern, uintptr_t rva, T detour, T *original) {
            const uintptr_t found = FindPattern(pattern);
            if (found != gBase + rva) {
                Core::Trace("map teleport: %s at %p, expected %p: not hooked", name, reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + rva));
                return;
            }
            const bool ok = MH_CreateHook(reinterpret_cast<void *>(found), reinterpret_cast<LPVOID>(detour), reinterpret_cast<void **>(original)) == MH_OK &&
                            MH_EnableHook(reinterpret_cast<void *>(found)) == MH_OK;
            Core::Trace("map teleport: %s at %p hooked: %s", name, reinterpret_cast<void *>(found), ok ? "yes" : "no");
        }

        void Init() {
            if (gInitDone) {
                return;
            }
            gInitDone = true;
            gBase     = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            gRayCastDown = reinterpret_cast<RayCastDownFn>(FindPattern("48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 40 F3 0F 10 02"));
            HookAt("AddCustomMarker", "48 89 5C 24 20 55 56 57 48 83 EC 40 8B", 0x3D839A0, &AddMarkerHook, &AddMarker_original);
            HookAt("SetWaypointPosition", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 99 48", 0x3E7B430, &SetWaypointHook, &SetWaypoint_original);
            Core::Trace("map teleport: ray cast %p (expected %p)", reinterpret_cast<void *>(gRayCastDown), reinterpret_cast<void *>(gBase + 0x1D76510));
        }

        bool ReadTarget(uintptr_t entity, float *out, bool *waypoint) {
            __try {
                const uintptr_t mc = *reinterpret_cast<const uintptr_t *>(entity + kEntityMap);
                if (!mc) {
                    return false;
                }
                if (*reinterpret_cast<const uint8_t *>(mc + kMapWaypoint + 0x0C)) {
                    std::memcpy(out, reinterpret_cast<const void *>(mc + kMapWaypoint), 12);
                    if (out[0] < 30000.0f) {
                        *waypoint = true;
                        return true;
                    }
                }
                const uintptr_t entries = *reinterpret_cast<const uintptr_t *>(mc + kMapMarkers);
                const uint32_t count    = *reinterpret_cast<const uint32_t *>(mc + kMapMarkers + 0x08);
                if (!entries || count == 0 || count > 50) {
                    return false;
                }
                std::memcpy(out, reinterpret_cast<const void *>(entries + (count - 1) * 0x28 + 0x18), 12);
                *waypoint = false;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // One cast: the hit's height. The result as the game's TargetPointToGround node prepares it; its heap
        // arrays (only past 4 and 8 entries) and its reference are not released (rare, small).
        bool CastDown(float x, float y, float z, float *hit) {
            __try {
                const uintptr_t module = *reinterpret_cast<const uintptr_t *>(gBase + kClientModule);
                const uintptr_t client = module ? *reinterpret_cast<const uintptr_t *>(module + 0x128) : 0;
                const uintptr_t world  = client ? *reinterpret_cast<const uintptr_t *>(client + 0x28) : 0;
                const uintptr_t phys   = world ? *reinterpret_cast<const uintptr_t *>(world + 0xD0) : 0;
                void *query            = phys ? *reinterpret_cast<void *const *>(phys + 0x18) : nullptr;
                if (!query) {
                    return false;
                }
                alignas(16) uint8_t result[0x1E0] {};
                *reinterpret_cast<uintptr_t *>(result + 0x40)  = reinterpret_cast<uintptr_t>(result + 0x58);
                *reinterpret_cast<uint32_t *>(result + 0x4C)   = 0x80000004;
                *reinterpret_cast<uint32_t *>(result + 0x50)   = 4;
                *reinterpret_cast<uintptr_t *>(result + 0x140) = reinterpret_cast<uintptr_t>(result + 0x158);
                *reinterpret_cast<uint32_t *>(result + 0x14C)  = 0x80000008;
                *reinterpret_cast<uint32_t *>(result + 0x150)  = 8;
                const float start[3] = {x, y, z};
                if (!gRayCastDown(query, start, reinterpret_cast<void *>(gBase + kRayFilter), result)) {
                    return false;
                }
                *hit = reinterpret_cast<const float *>(result + 8)[1];
                return std::isfinite(*hit);
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // The marker list's shape: entries of 0x28 bytes, the vtable 0x14590AD88 at +0x10 of each.
        bool LooksLikeMarkers(uintptr_t object, uintptr_t markerVtable) {
            __try {
                const uintptr_t entries = *reinterpret_cast<const uintptr_t *>(object + kMapMarkers);
                const uint32_t count    = *reinterpret_cast<const uint32_t *>(object + kMapMarkers + 0x08);
                return entries && count >= 1 && count <= 50 && *reinterpret_cast<const uintptr_t *>(entries + 0x10) == markerVtable;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        uintptr_t PointerAt(uintptr_t at) {
            __try {
                return *reinterpret_cast<const uintptr_t *>(at);
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        uintptr_t LocalEntity() {
            LocalPlayerState state;
            return ReadLocalPlayer(state) ? state.entity : 0;
        }

        void Teleport(const float *pos) {
            std::lock_guard lock(gPendingMutex);
            std::memcpy(gPendingPos, pos, 12);
            gPending = true;
        }
    } // namespace

    std::string FindMapComponent() {
        Init();
        const uintptr_t entity = LocalEntity();
        std::string out;
        char line[128];
        for (uintptr_t off = 0; entity && off < 0x800; off += 8) {
            const uintptr_t object = PointerAt(entity + off);
            if (object > 0x10000 && LooksLikeMarkers(object, gBase + 0x590AD88)) {
                std::snprintf(line, sizeof(line), "entity+0x%llX -> %p has markers\n", static_cast<unsigned long long>(off), reinterpret_cast<void *>(object));
                out += line;
            }
        }
        std::snprintf(line, sizeof(line), "entity %p scanned", reinterpret_cast<void *>(entity));
        return out + line;
    }

    bool ReadMapTarget(float out[3], bool *waypoint) {
        {
            std::lock_guard lock(gPlacedMutex);
            if (gPlaced) {
                std::memcpy(out, gPlacedPos, 12);
                if (waypoint) {
                    *waypoint = gPlacedWaypoint;
                }
                return true;
            }
        }
        const uintptr_t entity = LocalEntity();
        bool w = false;
        const bool ok = entity && ReadTarget(entity, out, &w);
        if (waypoint) {
            *waypoint = w;
        }
        return ok;
    }

    bool GroundHeight(float x, float z, float *y, float hint) {
        Init();
        if (!gRayCastDown) {
            return false;
        }
        // Down from high up: the first surface not far above the hint (the map's height, rough and a bit low:
        // a canopy or a roof well over it is passed through), else the top one. Never what lies under the
        // ground (our own character, caves): picked as "nearest the hint", it put us in the ground.
        float from = kCastFrom, hit = 0.0f, top = 0.0f;
        bool any = false;
        for (int i = 0; i < 12 && CastDown(x, from, z, &hit) && hit < from; ++i) {
            if (!any) {
                top = hit;
                any = true;
            }
            if (!std::isfinite(hint) || hit <= hint + 15.0f) {
                *y = hit;
                return true;
            }
            from = hit - 1.0f;
        }
        if (any) {
            *y = top;
        }
        return any;
    }

    std::string RequestMapTeleport() {
        if (gPhase != Phase::Idle) {
            return "a teleport to the map is already running";
        }
        gPhase = Phase::Requested;
        return "teleport to the map's marker requested";
    }

    void MapTeleportFrame() {
        Init();
        const Phase phase = gPhase;
        if (phase == Phase::Idle) {
            return;
        }
        if (phase == Phase::Requested) {
            bool waypoint = false;
            if (!ReadMapTarget(gTarget, &waypoint)) {
                Core::Trace("map teleport: no waypoint or marker");
                gPhase = Phase::Idle;
                return;
            }
            const bool heightOk = std::isfinite(gTarget[1]) && gTarget[1] > -500.0f && gTarget[1] < 3000.0f && gTarget[1] != 0.0f;
            gHint               = heightOk ? gTarget[1] : NAN;
            float ground        = 0.0f;
            if (GroundHeight(gTarget[0], gTarget[2], &ground, gHint)) {
                const float pos[3] = {gTarget[0], ground + 0.5f, gTarget[2]};
                Core::Trace("map teleport: %s at %.1f %.1f %.1f, ground %.1f now", waypoint ? "waypoint" : "marker", gTarget[0], gTarget[1], gTarget[2], ground);
                Teleport(pos);
                gPhase = Phase::Idle;
                return;
            }
            // Far: there first (the controller waits for the world), the ground once it is there.
            const float pos[3]  = {gTarget[0], heightOk ? gTarget[1] + 2.0f : 600.0f, gTarget[2]};
            Core::Trace("map teleport: %s at %.1f %.1f %.1f, no ground yet: there at %.1f first", waypoint ? "waypoint" : "marker", gTarget[0], gTarget[1], gTarget[2], pos[1]);
            Teleport(pos);
            gDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kWaitMs);
            gPhase    = Phase::WaitGround;
            return;
        }
        // WaitGround
        if (std::chrono::steady_clock::now() > gDeadline) {
            Core::Trace("map teleport: no ground found at %.1f %.1f", gTarget[0], gTarget[2]);
            gPhase = Phase::Idle;
            return;
        }
        LocalPlayerState me;
        if (!ReadLocalPlayer(me) || std::hypot(me.position[0] - gTarget[0], me.position[2] - gTarget[2]) > 30.0f) {
            return;
        }
        float ground = 0.0f;
        if (GroundHeight(gTarget[0], gTarget[2], &ground, gHint)) {
            const float pos[3] = {gTarget[0], ground + 0.5f, gTarget[2]};
            Core::Trace("map teleport: ground %.1f (we are at %.1f)", ground, me.position[1]);
            Teleport(pos);
            gPhase = Phase::Idle;
        }
    }

    void MapTeleportServerTick(uintptr_t localAgent) {
        float pos[3];
        {
            std::lock_guard lock(gPendingMutex);
            if (!gPending) {
                return;
            }
            gPending = false;
            std::memcpy(pos, gPendingPos, 12);
        }
        const bool ok = localAgent && RequestTeleport(localAgent, pos, 0.0f, false);
        Core::Trace("map teleport: teleport to %.1f %.1f %.1f %s", pos[0], pos[1], pos[2], ok ? "requested" : "REFUSED");
    }
} // namespace AvatarMP::Game
