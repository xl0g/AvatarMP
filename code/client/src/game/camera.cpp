#include <utils/safe_win32.h>

#include "camera.h"

#include "patterns.h"

#include "core/trace.h"

#include <cstdint>
#include <cstring>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gClientView = 0;
        float gMatrix[16] {};
        bool gHasMatrix = false;

        constexpr uintptr_t kViewDirty    = 0x270; // 0 = matrices up to date
        constexpr uintptr_t kViewViewProj = 0x460; // world-to-clip, row-major, row vectors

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
    } // namespace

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

    bool WorldToScreen(const float position[3], float width, float height, float &x, float &y, float &depth) {
        if (!gClientView) {
            return false;
        }
        float fresh[16];
        if (CopyMatrix(fresh)) {
            std::memcpy(gMatrix, fresh, sizeof(gMatrix));
            gHasMatrix = true;
        }
        if (!gHasMatrix) {
            return false;
        }
        const float *m = gMatrix;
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
