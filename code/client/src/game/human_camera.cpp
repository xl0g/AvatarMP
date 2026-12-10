#include <utils/safe_win32.h>

#include "human_camera.h"

#include "patterns.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cstring>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;
        std::atomic_bool gOn {false};
        std::atomic_bool gForced {false}; // the retargeted human (game/retarget.h): on whatever gOn says

        // Third-person camera (vtable 0x1463EB548): +0x170 distance, +0x174 anchor offset (x shoulder,
        // y height, z forward), +0x180 collision safe point, +0x346 "refresh from preset".
        constexpr uintptr_t kVtableRva = 0x63EB548;
        constexpr float kHeight        = 0.65f;
        constexpr float kDistance      = 1.00f; // (0.7 was much too close)
        constexpr float kShoulder      = 0.85f;
        // The ratios in use: the human's above, or a form's (game/forms.h SetHumanCameraScale).
        std::atomic<float> gHeight {kHeight}, gDistance {kDistance}, gShoulder {kShoulder};

        struct Fields {
            float distance;
            float anchor[3];
            float safe[3];
        };

        // Per camera: the game's own values and what we wrote (the game rewrites them from its
        // presets when the state changes: then they differ from ours, and are the new originals).
        uintptr_t gCamera = 0;
        bool gWritten     = false;
        Fields gOriginal {};
        Fields gOurs {};

        using Update_t           = void(__fastcall *)(uintptr_t, uintptr_t);
        Update_t Update_original = nullptr;

        void Read(uintptr_t cam, Fields &f) {
            std::memcpy(&f.distance, reinterpret_cast<const void *>(cam + 0x170), 4);
            std::memcpy(f.anchor, reinterpret_cast<const void *>(cam + 0x174), 12);
            std::memcpy(f.safe, reinterpret_cast<const void *>(cam + 0x180), 12);
        }

        void Write(uintptr_t cam, const Fields &f) {
            std::memcpy(reinterpret_cast<void *>(cam + 0x170), &f.distance, 4);
            std::memcpy(reinterpret_cast<void *>(cam + 0x174), f.anchor, 12);
            std::memcpy(reinterpret_cast<void *>(cam + 0x180), f.safe, 12);
        }

        void Adjust(uintptr_t cam) {
            __try {
                if (*reinterpret_cast<const uintptr_t *>(cam) != gBase + kVtableRva) {
                    return;
                }
                if (cam != gCamera) {
                    gCamera  = cam;
                    gWritten = false;
                }
                const bool on = gOn.load(std::memory_order_relaxed) || gForced.load(std::memory_order_relaxed);
                if (!on) {
                    if (gWritten) {
                        Write(cam, gOriginal);
                        *reinterpret_cast<uint8_t *>(cam + 0x346) = 1;
                        gWritten = false;
                        Core::Trace("human camera: back to the game's values");
                    }
                    return;
                }
                Fields now {};
                Read(cam, now);
                if (!gWritten || std::memcmp(&now, &gOurs, sizeof(now)) != 0) {
                    gOriginal = now;
                    static int traces = 0;
                    if (traces++ < 12) {
                        Core::Trace("human camera: game values distance %.2f, anchor %.2f %.2f %.2f, safe %.2f %.2f %.2f", now.distance, now.anchor[0], now.anchor[1], now.anchor[2], now.safe[0], now.safe[1], now.safe[2]);
                    }
                }
                gOurs           = gOriginal;
                gOurs.distance  = gOriginal.distance * gDistance.load(std::memory_order_relaxed);
                gOurs.anchor[0] = gOriginal.anchor[0] * gShoulder.load(std::memory_order_relaxed);
                gOurs.anchor[1] = gOriginal.anchor[1] * gHeight.load(std::memory_order_relaxed);
                // (Safe point kept: lowered, the camera's collision sweep hit the human puppet and
                // pulled the camera onto it.)
                Write(cam, gOurs);
                gWritten = true;
            }
            __except (AVATARMP_EXCEPT) {
                gCamera  = 0;
                gWritten = false;
            }
        }

        void __fastcall Update(uintptr_t cam, uintptr_t entity) {
            Adjust(cam);
            Update_original(cam, entity);
        }
    } // namespace

    bool InitHumanCamera() {
        gBase             = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto target = FindPattern("48 8B C4 48 89 58 10 48 89 78 20 55 48 8D 68 88");
        const bool ok     = target == gBase + 0x401C510 && MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&Update), reinterpret_cast<void **>(&Update_original)) == MH_OK;
        Core::Trace("human camera: update %p %s", reinterpret_cast<void *>(target), ok ? "hooked" : "NOT hooked");
        return ok;
    }

    void SetHumanCamera(bool on) {
        gOn = on;
    }

    void ForceHumanCamera(bool on) {
        gForced = on;
    }

    void SetHumanCameraScale(float distance, float height, float shoulder) {
        if (distance <= 0.0f) {
            distance = kDistance;
            height   = kHeight;
            shoulder = kShoulder;
        }
        gDistance = std::clamp(distance, 0.3f, 4.0f);
        gHeight   = std::clamp(height, 0.1f, 4.0f);
        gShoulder = std::clamp(shoulder, 0.0f, 3.0f);
    }
} // namespace AvatarMP::Game
