#include <utils/safe_win32.h>

#include "paint_pose.h"

#include "camera.h"
#include "local_player.h"

#include "core/crash.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        constexpr uintptr_t kCharState    = 0x1A8;
        constexpr uintptr_t kPose         = 0x4F8;
        constexpr uintptr_t kBoneIndexRva = 0x3DF0500; // (pose, name) -> bone index, the game's lookup (game/retarget.cpp)

        std::atomic<uintptr_t> gAgent {0};
        std::atomic<ULONGLONG> gWantedUntil {0};
        std::mutex gMutex;
        std::vector<float> gDrawn; // 16 a bone
        std::atomic_bool gFreeze {false};
        std::vector<float> gFrozen; // the pose held (animation thread only)

        bool WriteFloats(float *to, const float *from, size_t n) {
            __try {
                std::memcpy(to, from, n * sizeof(float));
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool Drawn(uintptr_t agent, const float **data, uint32_t *count) {
            __try {
                const uintptr_t state = *reinterpret_cast<const uintptr_t *>(agent + kCharState);
                const uintptr_t pose  = state ? *reinterpret_cast<const uintptr_t *>(state + kPose) : 0;
                *data                 = pose ? *reinterpret_cast<const float *const *>(pose) : nullptr;
                *count                = pose ? *reinterpret_cast<const uint32_t *>(pose + 8) : 0;
                return *data && *count && *count < 2048;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool CopyFloats(const float *from, float *to, size_t n) {
            __try {
                std::memcpy(to, from, n * sizeof(float));
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        int BoneIndex(uintptr_t agent, const char *name) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                const uintptr_t state = *reinterpret_cast<const uintptr_t *>(agent + kCharState);
                const uintptr_t pose  = state ? *reinterpret_cast<const uintptr_t *>(state + kPose) : 0;
                return pose ? reinterpret_cast<int(__fastcall *)(uintptr_t, const char *)>(base + kBoneIndexRva)(pose, name) : -1;
            }
            __except (AVATARMP_EXCEPT) {
                return -1;
            }
        }
    } // namespace

    void PaintPoseAfterUpdate(uintptr_t agent) {
        if (gAgent.exchange(agent, std::memory_order_relaxed) != agent) {
            gFrozen.clear(); // another character of ours
        }
        if (GetTickCount64() > gWantedUntil.load(std::memory_order_relaxed)) {
            gFrozen.clear();
            return;
        }
        const float *data = nullptr;
        uint32_t count    = 0;
        if (!Drawn(agent, &data, &count)) {
            return;
        }
        // Held: the first pose kept, written over each new one (the drawn buffer alternates, so every frame).
        if (gFreeze.load(std::memory_order_relaxed)) {
            if (gFrozen.size() != static_cast<size_t>(count) * 16) {
                gFrozen.assign(data, data + static_cast<size_t>(count) * 16);
            }
            else {
                WriteFloats(const_cast<float *>(data), gFrozen.data(), gFrozen.size());
            }
        }
        else {
            gFrozen.clear();
        }
        std::vector<float> copy(static_cast<size_t>(count) * 16);
        if (!CopyFloats(data, copy.data(), copy.size())) {
            return;
        }
        std::lock_guard lock(gMutex);
        gDrawn.swap(copy);
    }

    void SetPaintFreeze(bool on) {
        gFreeze.store(on, std::memory_order_relaxed);
    }

    std::vector<int> PaintBoneIndices(const std::vector<std::string> &names) {
        std::vector<int> out;
        const uintptr_t agent = gAgent.load(std::memory_order_relaxed);
        for (const auto &name : names) {
            out.push_back(agent ? BoneIndex(agent, name.c_str()) : -1);
        }
        return out;
    }

    bool PaintPose(const std::vector<int> &bones, std::vector<float> &out) {
        gWantedUntil.store(GetTickCount64() + 2000, std::memory_order_relaxed);
        out.assign(32 + bones.size() * 16, 0.0f);
        if (!CameraMatrices(out.data(), out.data() + 16)) {
            return false;
        }
        // The drawn pose is in the sector's frame, the camera in the world's: the marker bone (1) is the entity's
        // position there, so the difference moves the bones into the world.
        LocalPlayerState local;
        const bool hasLocal = ReadLocalPlayer(local);
        std::lock_guard lock(gMutex);
        if (gDrawn.empty() || gDrawn.size() < 32) {
            return false;
        }
        const size_t count = gDrawn.size() / 16;
        float shift[3] {};
        if (hasLocal) {
            for (int k = 0; k < 3; ++k) {
                shift[k] = local.position[k] - gDrawn[16 + 12 + k];
            }
        }
        for (size_t i = 0; i < bones.size(); ++i) {
            float *m = out.data() + 32 + i * 16;
            if (bones[i] >= 0 && static_cast<size_t>(bones[i]) < count) {
                std::memcpy(m, gDrawn.data() + bones[i] * 16, 16 * sizeof(float));
                for (int k = 0; k < 3; ++k) {
                    m[12 + k] += shift[k];
                }
            }
            else {
                m[0] = m[5] = m[10] = m[15] = 1.0f;
            }
        }
        return true;
    }

    std::string DescribePaintPose(const std::string &bone) {
        const auto index = PaintBoneIndices({bone});
        std::vector<float> pose;
        const bool ok = PaintPose(index, pose);
        LocalPlayerState local;
        const bool hasLocal = ReadLocalPlayer(local);
        char line[512];
        const float *m = pose.data() + 32;
        std::snprintf(line, sizeof(line), "agent %p bone %s = %d, pose %s; rows %.3f %.3f %.3f | %.3f %.3f %.3f | %.3f %.3f %.3f | pos %.3f %.3f %.3f; entity %.3f %.3f %.3f heading %.3f",
            reinterpret_cast<void *>(gAgent.load()), bone.c_str(), index[0], ok ? "ok" : "none yet", m[0], m[1], m[2], m[4], m[5], m[6], m[8], m[9], m[10], m[12], m[13], m[14],
            hasLocal ? local.position[0] : 0.0f, hasLocal ? local.position[1] : 0.0f, hasLocal ? local.position[2] : 0.0f, hasLocal ? local.heading : 0.0f);
        return line;
    }
} // namespace AvatarMP::Game
