#include <utils/safe_win32.h>

#include "camera.h"

#include "patterns.h"

#include "local_player.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gClientView = 0;
        float gMatrix[16] {};
        bool gHasMatrix = false;

        constexpr uintptr_t kViewDirty    = 0x270; // 0 = matrices up to date
        constexpr uintptr_t kViewViewProj = 0x460; // world-to-clip, row-major, row vectors
        constexpr uintptr_t kViewView     = 0x3A0; // world-to-view (the camera matrix inverted)
        constexpr uintptr_t kViewProj     = 0x420; // projection
        float gView[16] {}, gProjection[16] {};
        bool gHasPair = false;

        bool CopyPair(float *view, float *projection) {
            __try {
                if (*reinterpret_cast<const volatile int32_t *>(gClientView + kViewDirty) != 0) {
                    return false;
                }
                std::memcpy(view, reinterpret_cast<const void *>(gClientView + kViewView), sizeof(float) * 16);
                std::memcpy(projection, reinterpret_cast<const void *>(gClientView + kViewProj), sizeof(float) * 16);
                return *reinterpret_cast<const volatile int32_t *>(gClientView + kViewDirty) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The game writes the view without a lock: a copy is only taken while it reads as clean.
        bool CopyMatrix(float *out) {
            __try {
                if (*reinterpret_cast<const volatile int32_t *>(gClientView + kViewDirty) != 0) {
                    return false;
                }
                std::memcpy(out, reinterpret_cast<const void *>(gClientView + kViewViewProj), sizeof(float) * 16);
                return *reinterpret_cast<const volatile int32_t *>(gClientView + kViewDirty) == 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
        // Overlay projections: one view-projection per drawn frame, kept a few frames (SetCameraLag).
        std::atomic<uint32_t> gDrawFresh {0}, gDrawStale {0};
        ULONGLONG gStatsAt = 0;
        constexpr int kRing = 4;
        float gRing[kRing][16] {};
        int gRingAt = 0, gRingCount = 0;
        long long gLastProjection = 0;
        // The camera one frame back: the presented image is drawn with it (measured 2026-12-17 on video,
        // a turning camera: the current one put tags a frame ahead of the body, 5-45 px; one back, +-3 px).
        std::atomic<int> gCameraLag {1};
        std::atomic<float> gCameraSpin {0.0f}; // degrees per second

        // --- Portrait camera ---

        constexpr uintptr_t kUpdateClientViewRva = 0x3680CA0;
        constexpr uintptr_t kDescriptor          = 0x000; // camera-to-world: right, up, forward, position rows
        constexpr uintptr_t kDescriptorSecond    = 0x120;
        constexpr uintptr_t kDescriptorLocal     = 0x0E4; // position less its sector (float[3])

        struct Portrait {
            bool on        = false;
            bool hasSide   = false;
            float distance = 4.0f, height = 1.6f, side = 0.0f, look = -1.0f, orbit = 0.0f;
            float from[2] {};   // horizontal direction from the character towards the camera
            float center[2] {}; // where the model shows, from the entity's position (x, z)
            bool fixed = false; // a world point looked at from a world position (SetLookAtCamera)
            float fixedEye[3] {}, fixedTarget[3] {};
        };
        std::mutex gPortraitMutex;
        Portrait gPortrait;

        using UpdateClientView_t                     = void(__fastcall *)(uintptr_t);
        UpdateClientView_t UpdateClientView_original = nullptr;

        void Normalize(float v[3]) {
            const float l = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            if (l > 1e-5f) {
                v[0] /= l, v[1] /= l, v[2] /= l;
            }
        }

        void Cross(const float a[3], const float b[3], float out[3]) {
            out[0] = a[1] * b[2] - a[2] * b[1];
            out[1] = a[2] * b[0] - a[0] * b[2];
            out[2] = a[0] * b[1] - a[1] * b[0];
        }

        // The render places the camera with the descriptor's split position (+0xE4: float[3] local, int16[3]
        // sector of 1024 m), not with row 3: both get ours.
        void WriteDescriptor(uintptr_t descriptor, const float rows[16]) {
            std::memcpy(reinterpret_cast<float *>(descriptor), rows, sizeof(float) * 16);
            float *local          = reinterpret_cast<float *>(descriptor + kDescriptorLocal);
            const int16_t *sector = reinterpret_cast<const int16_t *>(descriptor + kDescriptorLocal + 12);
            static ULONGLONG lastTrace = 0;
            if (GetTickCount64() - lastTrace > 10000) {
                lastTrace = GetTickCount64();
                Core::Trace("portrait camera: game split position %.2f %.2f %.2f + sector %d %d %d (= %.1f %.1f %.1f)", local[0], local[1], local[2], sector[0], sector[1], sector[2],
                    local[0] + sector[0] * 1024.0f, local[1] + sector[1] * 1024.0f, local[2] + sector[2] * 1024.0f);
            }
            for (int i = 0; i < 3; ++i) {
                local[i] = rows[12 + i] - sector[i] * 1024.0f;
            }
            // The third-person camera frames the character off-centre with a projection offset (+0x108,
            // from camera vf+0x98): none for a portrait. The projection is made again (+0xE0 dirty).
            float *offset = reinterpret_cast<float *>(descriptor + 0x108);
            static ULONGLONG lastOffsetTrace = 0;
            if (GetTickCount64() - lastOffsetTrace > 10000) {
                lastOffsetTrace = GetTickCount64();
                Core::Trace("portrait camera: game projection offset %.4f %.4f", offset[0], offset[1]);
            }
            offset[0] = 0.0f;
            offset[1] = 0.0f;
            *reinterpret_cast<int32_t *>(descriptor + 0xE0) = 1;
        }

        // The active camera's camera-to-world matrix (its vf+0x30 getter returns the storage it keeps):
        // RClient_Module -> client +0x128 -> world +0x28 -> cameras +0x418 -> active +0x48 (docs/re/camera.md).
        float *ActiveCameraMatrix(uintptr_t module) {
            const uintptr_t client = *reinterpret_cast<const uintptr_t *>(module + 0x128);
            const uintptr_t world  = client ? *reinterpret_cast<const uintptr_t *>(client + 0x28) : 0;
            const uintptr_t set    = world ? *reinterpret_cast<const uintptr_t *>(world + 0x418) : 0;
            const uintptr_t cam    = set ? *reinterpret_cast<const uintptr_t *>(set + 0x48) : 0;
            if (!cam) {
                return nullptr;
            }
            const uintptr_t vtable = *reinterpret_cast<const uintptr_t *>(cam);
            using Matrix_t         = float *(__fastcall *)(uintptr_t);
            return reinterpret_cast<Matrix_t>(*reinterpret_cast<const uintptr_t *>(vtable + 0x30))(cam);
        }

        float gRows[16] {};
        bool gHasRows = false;

        void ApplyPortrait() {
            Portrait p;
            {
                std::lock_guard lock(gPortraitMutex);
                if (!gPortrait.on) {
                    return;
                }
                // Test: the portrait camera turning by itself (SetCameraSpin), to watch overlays follow a turning camera.
                static ULONGLONG spunAt = 0;
                const ULONGLONG now     = GetTickCount64();
                if (const float spin = gCameraSpin.load(std::memory_order_relaxed); spin != 0.0f && spunAt) {
                    gPortrait.orbit = std::remainder(gPortrait.orbit + spin * 0.0174533f * static_cast<float>(now - spunAt) / 1000.0f, 6.2831853f);
                }
                spunAt = now;
                p = gPortrait;
            }
            LocalPlayerState local;
            if (!gClientView || !ReadLocalPlayer(local)) {
                return;
            }
            const float *game = reinterpret_cast<const float *>(gClientView + kDescriptor);
            if (!p.hasSide) {
                // In front of the character, whichever way the game's camera was turned: its facing is
                // (sin heading, cos heading) on the ground, as everywhere else (puppet_animation.cpp).
                p.center[0] = 0.0f;
                p.center[1] = 0.0f;
                p.from[0]   = std::sin(local.heading);
                p.from[1]   = std::cos(local.heading);
                p.hasSide = true;
                std::lock_guard lock(gPortraitMutex);
                gPortrait.from[0]   = p.from[0];
                gPortrait.from[1]   = p.from[1];
                gPortrait.center[0] = p.center[0];
                gPortrait.center[1] = p.center[1];
                gPortrait.hasSide = true;
            }
            // Which way "right" turns in this engine, read off the game's own rows.
            float gameRight[3] {game[0], game[1], game[2]}, gameUp[3] {game[4], game[5], game[6]}, gameForward[3] {game[8], game[9], game[10]};
            float check[3];
            Cross(gameUp, gameForward, check);
            const float hand = check[0] * gameRight[0] + check[1] * gameRight[1] + check[2] * gameRight[2] >= 0.0f ? 1.0f : -1.0f;

            const float worldUp[3] {0.0f, 1.0f, 0.0f};
            const float cx = local.position[0] + p.center[0], cz = local.position[2] + p.center[1];
            const float targetHeight = p.look >= 0.0f ? p.look : p.height * 0.85f;
            float target[3] {cx, local.position[1] + targetHeight, cz};
            const float co = std::cos(p.orbit), so = std::sin(p.orbit);
            const float from[2] {p.from[0] * co - p.from[1] * so, p.from[0] * so + p.from[1] * co};
            float eye[3] {cx + from[0] * p.distance, local.position[1] + p.height, cz + from[1] * p.distance};
            if (p.fixed) {
                std::memcpy(target, p.fixedTarget, sizeof(target));
                std::memcpy(eye, p.fixedEye, sizeof(eye));
                p.side = 0.0f;
            }
            float forward[3] {target[0] - eye[0], target[1] - eye[1], target[2] - eye[2]};
            Normalize(forward);
            float right[3];
            Cross(worldUp, forward, right);
            right[0] *= hand, right[1] *= hand, right[2] *= hand;
            Normalize(right);
            // Shifted to the camera's left: the character shows right of the middle.
            eye[0] -= right[0] * p.side;
            eye[2] -= right[2] * p.side;
            float up[3];
            Cross(forward, right, up);
            up[0] *= hand, up[1] *= hand, up[2] *= hand;
            Normalize(up);
            static ULONGLONG lastTrace = 0;
            if (GetTickCount64() - lastTrace > 10000) {
                lastTrace = GetTickCount64();
                Core::Trace("portrait camera: player %.1f %.1f %.1f; game cam %.1f %.1f %.1f fwd %.2f %.2f %.2f; ours %.1f %.1f %.1f fwd %.2f %.2f %.2f, hand %.0f", local.position[0], local.position[1], local.position[2],
                    game[12], game[13], game[14], game[8], game[9], game[10], eye[0], eye[1], eye[2], forward[0], forward[1], forward[2], hand);
            }
            const float rows[16] {right[0], right[1], right[2], 0.0f, up[0], up[1], up[2], 0.0f, forward[0], forward[1], forward[2], 0.0f, eye[0], eye[1], eye[2], 1.0f};
            std::memcpy(gRows, rows, sizeof(rows));
            gHasRows = true;
            WriteDescriptor(gClientView + kDescriptor, rows);
            WriteDescriptor(gClientView + kDescriptorSecond, rows);
            *reinterpret_cast<volatile int32_t *>(gClientView + kViewDirty) = 1;
        }

        bool PortraitOn() {
            std::lock_guard lock(gPortraitMutex);
            return gPortrait.on;
        }

        void WriteActiveCamera(uintptr_t module) {
            if (!PortraitOn()) {
                gHasRows = false;
                return;
            }
            if (!gHasRows) {
                return;
            }
            if (float *m = ActiveCameraMatrix(module)) {

                static ULONGLONG lastTrace = 0;
                if (GetTickCount64() - lastTrace > 3000) {
                    lastTrace = GetTickCount64();
                    const float *d = reinterpret_cast<const float *>(gClientView + kDescriptor);
                    Core::Trace("portrait camera: raw camera rows r %.2f %.2f %.2f | u %.2f %.2f %.2f | f %.2f %.2f %.2f | p %.1f %.1f %.1f", m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10], m[12], m[13], m[14]);
                    Core::Trace("portrait camera: descriptor rows r %.2f %.2f %.2f | u %.2f %.2f %.2f | f %.2f %.2f %.2f | p %.1f %.1f %.1f", d[0], d[1], d[2], d[4], d[5], d[6], d[8], d[9], d[10], d[12], d[13], d[14]);
                }
                std::memcpy(m, gRows, sizeof(gRows));
            }
        }

        void __fastcall UpdateClientView(uintptr_t module) {
            // Before the game reads its camera: ours in the camera itself (the frame's render view comes from it).
            __try {
                WriteActiveCamera(module);
            }
            __except (AVATARMP_EXCEPT) {
            }
            UpdateClientView_original(module);
            __try {
                ApplyPortrait();
            }
            __except (AVATARMP_EXCEPT) {
            }
        }
    } // namespace

    bool InitPortraitCamera() {
        const uintptr_t base   = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const uintptr_t target = FindPattern("48 8B C4 55 53 56 57 48 8D A8 D8");
        const bool ok          = gClientView && target == base + kUpdateClientViewRva
                       && MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&UpdateClientView), reinterpret_cast<void **>(&UpdateClientView_original)) == MH_OK;
        Core::Trace("portrait camera: client view update %p %s", reinterpret_cast<void *>(target), ok ? "hooked" : "NOT hooked");
        return ok;
    }

    void SetPortraitCamera(bool on, float distance, float height, float side, float look, float orbit) {
        std::lock_guard lock(gPortraitMutex);
        if (on && !gPortrait.on) {
            gPortrait.hasSide = false; // the side is taken from the game's camera on the next frame
        }
        gPortrait.on       = on;
        gPortrait.distance = distance;
        gPortrait.height   = height;
        gPortrait.side     = side;
        gPortrait.look     = look;
        gPortrait.orbit    = orbit;
        static bool wasOn = false;
        if (on != wasOn) {
            wasOn = on;
            Core::Trace("portrait camera: %s (distance %.1f, height %.1f, side %.1f)", on ? "on" : "off", distance, height, side);
        }
    }

    void SetLookAtCamera(bool on, const float target[3], float distance, float height, float yaw) {
        std::lock_guard lock(gPortraitMutex);
        gPortrait.fixed = on;
        gPortrait.on    = on;
        if (on) {
            std::memcpy(gPortrait.fixedTarget, target, sizeof(gPortrait.fixedTarget));
            gPortrait.fixedEye[0] = target[0] + std::sin(yaw) * distance;
            gPortrait.fixedEye[1] = target[1] + height;
            gPortrait.fixedEye[2] = target[2] + std::cos(yaw) * distance;
            gPortrait.hasSide = false;
        }
    }

    void SetCameraLag(int frames) {
        gCameraLag = std::clamp(frames, 0, 3);
        Core::Trace("camera: projections use the camera %d frame(s) back", gCameraLag.load());
    }

    void SetCameraSpin(float degreesPerSecond) {
        gCameraSpin = degreesPerSecond;
        Core::Trace("camera: portrait spin %.0f deg/s", degreesPerSecond);
    }

    bool InitCamera() {
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const uintptr_t fn   = FindPattern("48 8B C4 48 89 58 08 48 89 70 10 57 48 81 EC A0 00 00 00 0F 29 70 E8 48 8B F1 0F 29 78 D8 48 8D");
        if (fn) {
            gClientView = fn + 0x25 + *reinterpret_cast<const int32_t *>(fn + 0x21);
        }
        Core::Trace("camera: client view at %p (expected %p)", reinterpret_cast<void *>(gClientView), reinterpret_cast<void *>(base + 0x9AD9910));
        if (gClientView != base + 0x9AD9910) {
            gClientView = 0;
        }
        return gClientView != 0;
    }

    bool CameraMatrices(float view[16], float projection[16]) {
        if (!gClientView) {
            return false;
        }
        float freshView[16], freshProjection[16];
        if (CopyPair(freshView, freshProjection)) {
            std::memcpy(gView, freshView, sizeof(gView));
            std::memcpy(gProjection, freshProjection, sizeof(gProjection));
            gHasPair = true;
        }
        if (!gHasPair) {
            return false;
        }
        std::memcpy(view, gView, sizeof(gView));
        std::memcpy(projection, gProjection, sizeof(gProjection));
        return true;
    }

    bool WorldToScreen(const float position[3], float width, float height, float &x, float &y, float &depth) {
        if (!gClientView) {
            return false;
        }
        // One matrix per drawn frame (the overlay's projections of a frame come within microseconds;
        // a gap over 4 ms starts the next frame), kept for a few frames: the image being presented may
        // have been rendered with the camera of an earlier frame than the one the game holds now.
        {
            LARGE_INTEGER now, freq;
            QueryPerformanceCounter(&now);
            QueryPerformanceFrequency(&freq);
            if (now.QuadPart - gLastProjection > freq.QuadPart / 250 || !gHasMatrix) {
                float fresh[16];
                if (CopyMatrix(fresh)) {
                    std::memcpy(gMatrix, fresh, sizeof(gMatrix));
                    gHasMatrix = true;
                    ++gDrawFresh;
                }
                else {
                    ++gDrawStale;
                }
                if (gHasMatrix) {
                    gRingAt = (gRingAt + 1) % kRing;
                    std::memcpy(gRing[gRingAt], gMatrix, sizeof(gMatrix));
                    gRingCount = std::min(gRingCount + 1, kRing);
                }
            }
            gLastProjection = now.QuadPart;
        }
        if (!gHasMatrix) {
            return false;
        }
        const int lag  = std::min(gCameraLag.load(std::memory_order_relaxed), gRingCount - 1);
        const float *m = gRing[(gRingAt + kRing - std::max(lag, 0)) % kRing];
        if (const ULONGLONG now = GetTickCount64(); now - gStatsAt >= 5000) {
            gStatsAt = now;
            Core::Trace("camera: in 5 s, %u frames read the view fresh, %u kept an older one (view dirty); projections use the camera %d frame(s) back",
                gDrawFresh.exchange(0), gDrawStale.exchange(0), gCameraLag.load());
        }
        const float px = position[0], py = position[1], pz = position[2];
        const float cx = px * m[0] + py * m[4] + pz * m[8] + m[12];
        const float cy = px * m[1] + py * m[5] + pz * m[9] + m[13];
        const float cw = px * m[3] + py * m[7] + pz * m[11] + m[15];
        if (cw < 0.1f) {
            return false;
        }
        x     = (cx / cw * 0.5f + 0.5f) * width;
        y     = (0.5f - cy / cw * 0.5f) * height;
        depth = cw;
        return true;
    }
} // namespace AvatarMP::Game
