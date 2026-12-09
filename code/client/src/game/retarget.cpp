#include <utils/safe_win32.h>

#include "retarget.h"

#include "human_camera.h"
#include "human_look.h"
#include "player_clone.h"
#include "server_world.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <cmath>
#include <atomic>
#include <cstring>
#include <mutex>
#include <intrin.h>
#include <unordered_map>
#include <utility>
#include <cstdio>
#include <tuple>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        // docs/re/play_as_human.md 11.
        constexpr uintptr_t kCharState     = 0x1A8; // agent -> char state
        constexpr uintptr_t kPose          = 0x4F8; // char state -> bone matrices
        constexpr uintptr_t kHolder        = 0x850; // agent: embedded object, vf0 -> skeleton holder
        constexpr uintptr_t kSkeletonOfRva = 0x2D5E760; // (holder, 0) -> skeleton resource
        constexpr uintptr_t kSectorScaleRva = 0x60C1C8C; // float: a sector unit in metres

        struct Pair {
            int source;
            int target;
        };

        // Quaternions as the pose holds them: x, y, z, w.
        struct Quat {
            float x, y, z, w;
        };
        Quat Mul(const Quat &a, const Quat &b) {
            return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x, a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
        }
        Quat Conj(const Quat &q) {
            return {-q.x, -q.y, -q.z, q.w};
        }
        // From a row-major rotation (rows = the bone's axes, row vectors), as the game's 4x4.
        Quat FromRows(const float *m) {
            const float m00 = m[0], m01 = m[1], m02 = m[2], m10 = m[4], m11 = m[5], m12 = m[6], m20 = m[8], m21 = m[9], m22 = m[10];
            const float trace = m00 + m11 + m22;
            Quat q {};
            if (trace > 0.0f) {
                const float s = std::sqrt(trace + 1.0f) * 2.0f;
                q = {(m12 - m21) / s, (m20 - m02) / s, (m01 - m10) / s, 0.25f * s};
            }
            else if (m00 > m11 && m00 > m22) {
                const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
                q = {0.25f * s, (m01 + m10) / s, (m20 + m02) / s, (m12 - m21) / s};
            }
            else if (m11 > m22) {
                const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
                q = {(m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m20 - m02) / s};
            }
            else {
                const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
                q = {(m20 + m02) / s, (m12 + m21) / s, 0.25f * s, (m01 - m10) / s};
            }
            return q;
        }
        std::vector<Quat> gSourceRest, gTargetRest; // each skeleton's rest local rotations, by bone
        std::vector<float> gTargetRestTranslations;  // the target's rest local translations, 3 a bone
        float gHeightRatio = 0.72f;                  // target pelvis rest offset / source's

        std::mutex gMutex;
        uintptr_t gTarget = 0, gSource = 0;
        float gScale      = 0.72f;
        std::vector<Pair> gPairs; // shared bones, by index in each skeleton
        int gSourcePelvis = -1, gTargetPelvis = -1;
        uint32_t gFrames  = 0;
        uintptr_t gTargetForFollow = 0, gSourceForFollow = 0; // the last SetRetargetTest's client agents
        // What we wrote into one target bone last frame, and how often it was still there before the
        // next update (else something else wrote the pose in between).
        float gWritten[16] {};
        bool gHasWritten   = false;
        uint32_t gKept = 0, gChanged = 0, gChangedByUpdate = 0;
        float gBeforeUpdate[16] {};

        // The skeleton's sorted {name id, bone} pairs (global name ids): where they are, or false.
        bool FindNameMap(uintptr_t agent, const int **pairs, uint32_t *count) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                const uintptr_t holderObject = agent + kHolder;
                const auto vf0               = (*reinterpret_cast<uintptr_t(__fastcall *const *const *)(uintptr_t)>(holderObject))[0];
                const uintptr_t holder       = vf0(holderObject);
                if (!holder) {
                    return false;
                }
                const uintptr_t skeleton = reinterpret_cast<uintptr_t(__fastcall *)(uintptr_t, uint32_t)>(base + kSkeletonOfRva)(holder, 0);
                if (!skeleton) {
                    return false;
                }
                const uintptr_t map = *reinterpret_cast<const uintptr_t *>(skeleton + 0x60) + 0x58;
                *pairs              = *reinterpret_cast<const int *const *>(map + 0x80);
                *count              = *reinterpret_cast<const uint32_t *>(map + 0x88);
                return *pairs && *count && *count <= 2048;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool ReadNameMap(uintptr_t agent, std::vector<std::pair<int, int>> &out) {
            const int *pairs = nullptr;
            uint32_t count   = 0;
            if (!FindNameMap(agent, &pairs, &count)) {
                return false;
            }
            std::vector<int> raw(static_cast<size_t>(count) * 2);
            std::memcpy(raw.data(), pairs, raw.size() * sizeof(int));
            out.clear();
            for (uint32_t i = 0; i < count; ++i) {
                // The bone is the low 16 bits (the game's lookup returns a short): the high ones hold
                // something else in the human skeleton's map.
                out.emplace_back(raw[i * 2], raw[i * 2 + 1] & 0xFFFF);
            }
            return true;
        }

        // A bone's index by name, the game's own lookup (0x143DF0500 on the agent's pose), or -1.
        int BoneIndex(uintptr_t agent, const char *name) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                const uintptr_t state = *reinterpret_cast<const uintptr_t *>(agent + kCharState);
                const uintptr_t pose  = state ? *reinterpret_cast<const uintptr_t *>(state + kPose) : 0;
                return pose ? reinterpret_cast<int(__fastcall *)(uintptr_t, const char *)>(base + 0x3DF0500)(pose, name) : -1;
            }
            __except (AVATARMP_EXCEPT) {
                return -1;
            }
        }

        // The skeleton's rest local transforms (*(res+0x2840), 4x4 per bone, 0x143D99AF0) as rotations.
        bool ReadRestMatrices(uintptr_t agent, std::vector<float> &out, uint32_t count) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const float *rest    = nullptr;
            __try {
                const uintptr_t holderObject = agent + kHolder;
                const auto vf0               = (*reinterpret_cast<uintptr_t(__fastcall *const *const *)(uintptr_t)>(holderObject))[0];
                const uintptr_t holder       = vf0(holderObject);
                const uintptr_t skeleton     = holder ? reinterpret_cast<uintptr_t(__fastcall *)(uintptr_t, uint32_t)>(base + kSkeletonOfRva)(holder, 0) : 0;
                rest                         = skeleton ? *reinterpret_cast<const float *const *>(skeleton + 0x2840) : nullptr;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
            if (!rest) {
                return false;
            }
            out.assign(rest, rest + count * 16);
            return true;
        }

        void ReadRest(uintptr_t agent, uint32_t count, std::vector<Quat> &out, std::vector<float> *translations = nullptr) {
            std::vector<float> matrices;
            out.clear();
            if (translations) {
                translations->clear();
            }
            if (!count || !ReadRestMatrices(agent, matrices, count)) {
                return;
            }
            for (uint32_t i = 0; i < count; ++i) {
                out.push_back(FromRows(matrices.data() + i * 16));
                if (translations) {
                    translations->insert(translations->end(), matrices.data() + i * 16 + 12, matrices.data() + i * 16 + 15);
                }
            }
        }

        float Length3(const float *v) {
            return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        }

        void BuildPairs(uintptr_t target, uintptr_t source) {
            std::vector<std::pair<int, int>> sourceMap, targetMap;
            gPairs.clear();
            gSourcePelvis = gTargetPelvis = -1;
            if (!ReadNameMap(source, sourceMap) || !ReadNameMap(target, targetMap)) {
                Core::Trace("retarget: skeleton name maps not read (source %p, target %p)", reinterpret_cast<void *>(source), reinterpret_cast<void *>(target));
                return;
            }
            // (The maps are not in an order a binary search over both can rely on: 30 found that way
            // of the 98 shared names, 2026-11-27.)
            std::unordered_map<int, int> targetById;
            for (const auto &[id, bone] : targetMap) {
                targetById.emplace(id, bone);
            }
            for (const auto &[id, sourceBone] : sourceMap) {
                if (const auto found = targetById.find(id); found != targetById.end()) {
                    gPairs.push_back({sourceBone, found->second});
                }
            }
            std::sort(gPairs.begin(), gPairs.end(), [](const Pair &a, const Pair &b) {
                return a.source < b.source;
            });
            std::vector<float> sourceRestTranslations;
            ReadRest(source, static_cast<uint32_t>(sourceMap.size()), gSourceRest, &sourceRestTranslations);
            ReadRest(target, static_cast<uint32_t>(targetMap.size()), gTargetRest, &gTargetRestTranslations);
            Core::Trace("retarget: rest poses read: source %zu, target %zu", gSourceRest.size(), gTargetRest.size());
            gSourcePelvis = BoneIndex(source, "C_pelvis");
            gTargetPelvis = BoneIndex(target, "C_pelvis");
            // The human's size against the Na'vi's: their pelvis' rest offsets from the root.
            if (gSourcePelvis >= 0 && gTargetPelvis >= 0 && static_cast<size_t>(gSourcePelvis * 3 + 2) < sourceRestTranslations.size()
                && static_cast<size_t>(gTargetPelvis * 3 + 2) < gTargetRestTranslations.size()) {
                const float source = Length3(sourceRestTranslations.data() + gSourcePelvis * 3), target = Length3(gTargetRestTranslations.data() + gTargetPelvis * 3);
                if (source > 0.1f && target > 0.1f) {
                    gHeightRatio = target / source;
                }
            }
            Core::Trace("retarget: height ratio %.3f (pelvis rest offsets)", gHeightRatio);
            Core::Trace("retarget: %zu shared bones of %zu (source) and %zu (target); pelvis %d -> %d", gPairs.size(), sourceMap.size(), targetMap.size(), gSourcePelvis, gTargetPelvis);
        }

        bool ReadPointer(uintptr_t address, uintptr_t *out) {
            __try {
                *out = *reinterpret_cast<const uintptr_t *>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        struct Bones {
            float *matrices;
            int count;
            float sector[3];
        };

        bool ReadBones(uintptr_t agent, Bones &out, float sectorScale) {
            __try {
                const uintptr_t state = *reinterpret_cast<const uintptr_t *>(agent + kCharState);
                const uintptr_t pose  = state ? *reinterpret_cast<const uintptr_t *>(state + kPose) : 0;
                if (!pose) {
                    return false;
                }
                out.matrices = *reinterpret_cast<float *const *>(pose);
                out.count    = *reinterpret_cast<const int *>(pose + 8);
                for (int i = 0; i < 3; ++i) {
                    out.sector[i] = static_cast<float>(*reinterpret_cast<const int16_t *>(pose + 0x74 + i * 2)) * sectorScale;
                }
                return out.matrices && out.count > 0 && out.count < 2048;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void Apply(uintptr_t target, uintptr_t source, float scale) {
            const uintptr_t base    = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const float sectorScale = *reinterpret_cast<const float *>(base + kSectorScaleRva);
            Bones from {}, to {};
            const bool readFrom = ReadBones(source, from, sectorScale), readTo = ReadBones(target, to, sectorScale);
            if (!readFrom || !readTo || gSourcePelvis < 0 || gSourcePelvis >= from.count || gTargetPelvis < 0 || gTargetPelvis >= to.count) {
                static int traces = 0;
                if (traces++ < 3) {
                    Core::Trace("retarget: not applied: source read %d (%p, %d bones), target read %d (%p, %d bones), pelvis %d / %d", readFrom, static_cast<void *>(from.matrices), from.count, readTo,
                        static_cast<void *>(to.matrices), to.count, gSourcePelvis, gTargetPelvis);
                }
                return;
            }
            __try {
                const float *sourcePelvis = from.matrices + gSourcePelvis * 16 + 12;
                const float *targetPelvis = to.matrices + gTargetPelvis * 16 + 12;
                float anchor[3], origin[3];
                for (int i = 0; i < 3; ++i) {
                    origin[i] = sourcePelvis[i] + from.sector[i]; // world
                    anchor[i] = targetPelvis[i] + to.sector[i];
                }
                for (const Pair &pair : gPairs) {
                    if (pair.source >= from.count || pair.target >= to.count) {
                        continue;
                    }
                    const float *s = from.matrices + pair.source * 16;
                    float *t       = to.matrices + pair.target * 16;
                    std::memcpy(t, s, sizeof(float) * 12); // rotation rows (and their w)
                    for (int i = 0; i < 3; ++i) {
                        const float world = anchor[i] + (s[12 + i] + from.sector[i] - origin[i]) * scale;
                        t[12 + i]         = world - to.sector[i];
                    }
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }
    } // namespace

    // --- The animated pose: the animation instance's local pose after its evaluation ---
    namespace {
        constexpr uintptr_t kEvalRva          = 0x18CDBB0; // (instance, frame, ...) per character, job thread
        constexpr uint8_t kEvalStart[]        = {0x48, 0x8B, 0xC4, 0x53, 0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00};
        // instance: {vec4* data; u32 count} each, per bone: +0x1410 translations, +0x1420 rotations
        // (unit quaternions, w first), +0x1430 scales (read live, 2026-11-27).
        constexpr uintptr_t kPoseRotations    = 0x1420;
        using Eval_t                          = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        Eval_t Eval_original                  = nullptr;
        std::mutex gEvalMutex;
        // Instances evaluated lately, for FindInstance's fallback: a fixed table written without a lock, each
        // instance in its hashed slot (a newer one takes it over), so every evaluation costs a load at most.
        constexpr size_t kSeenSlots = 1024;
        std::atomic<uintptr_t> gSeen[kSeenSlots] {};
        void NoteSeen(uintptr_t instance) {
            auto &slot = gSeen[(instance >> 4) * 0x9E3779B97F4A7C15ull >> 54];
            if (slot.load(std::memory_order_relaxed) != instance) {
                slot.store(instance, std::memory_order_relaxed);
            }
        }
        // Atomic so that every other instance's evaluation leaves before gEvalMutex (perf audit 2026-12-09);
        // written under gEvalMutex.
        std::atomic<uintptr_t> gSourceInstance {0}, gTargetInstance {0};

        std::vector<float> gSourceRotations; // the source's last local rotations, 4 floats a bone
        std::vector<Pair> gEvalPairs;        // gPairs as of the last SetRetargetTest, under gEvalMutex
        std::vector<Quat> gEvalSourceRest, gEvalTargetRest;
        std::vector<float> gSourceTranslations;          // the source's last local translations, 4 a bone
        std::vector<float> gEvalTargetRestTranslations;  // as gTargetRestTranslations
        float gEvalHeightRatio = 0.72f;
        int gEvalTargetPelvis = -1, gEvalSourceRoot = -1;
        uint32_t gEvalApplied = 0;
        // The target's weapon bones (C_weaponMain on the upper back, the hands' weapon bones): they
        // take the source's translations too, at the target's size, so what the target holds is where
        // the source holds its weapon. With its own, the NPC's rifle hung from the hip to the knee
        // (docs/re/play_as_human.md 11.4).
        std::vector<int> gEvalWeaponBones;
        std::atomic<bool> gHideNpcWeapon {false};
        std::atomic<bool> gKeepNpcWeapon {false};
        std::vector<int> gEvalWeaponTree; // the weapon bones and their descendants
        // Target bones with one more parent than in the source (the human's thumb hangs from a thumb
        // base, the Na'vi's from the hand): {bone, the extra parent}. The copied rotation is taken
        // back through that parent's own, so the bone points as the source's from the same grand-
        // parent; copied as is, the human's thumbs were 100-130 degrees off (play_as_human.md 11.5).
        struct ExtraParent {
            int bone;
            int parent;
        };
        std::vector<ExtraParent> gEvalExtraParents;
        // The legs' bones in each skeleton (lower leg, foot): the root and pelvis translations are
        // scaled by the legs' length ratio, read from the live poses (0.623 for the human against the
        // Na'vi). The skeleton rest offsets gave 1.0 and the human's feet hung 55 cm above the ground.
        int gEvalSourceLeg[2] = {-1, -1}, gEvalTargetLeg[2] = {-1, -1};
        float gEvalWeaponScale = 0.72f;
        // 0: the source's local rotation as it is; 1: its motion from its rest pose onto the target's.
        // Switched live (console: wi <traced address> 0|1).
        uint32_t gRetargetMode = 5; // 0 local copy, 1 rest-relative, 2 world (WorldRetarget)

        bool TranslationsOf(uintptr_t instance, float **data, uint32_t *count) {
            __try {
                *data  = *reinterpret_cast<float *const *>(instance + 0x1410);
                *count = *reinterpret_cast<const uint32_t *>(instance + 0x1418);
                return *data && *count && *count < 2048;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool ScalesOf(uintptr_t instance, float **data, uint32_t *count) {
            __try {
                *data  = *reinterpret_cast<float *const *>(instance + 0x1430);
                *count = *reinterpret_cast<const uint32_t *>(instance + 0x1438);
                return *data && *count && *count < 2048;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool RotationsOf(uintptr_t instance, float **data, uint32_t *count) {
            __try {
                *data  = *reinterpret_cast<float *const *>(instance + kPoseRotations);
                *count = *reinterpret_cast<const uint32_t *>(instance + kPoseRotations + 8);
                return *data && *count && *count < 2048;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // The skeleton's parent list, the game's (0x14181C210 on the skeleton resource, which is the
        // animation instance here): *(instance+0x60)+0x80 = {int16 *parents; u32 count}, -1 the root.
        bool ParentsRaw(uintptr_t instance, const int16_t **data, uint32_t *count) {
            __try {
                const uintptr_t list = *reinterpret_cast<const uintptr_t *>(instance + 0x60) + 0x80;
                *data                = *reinterpret_cast<const int16_t *const *>(list);
                *count               = *reinterpret_cast<const uint32_t *>(list + 8);
                return *data && *count && *count < 2048;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        bool ReadParents(uintptr_t instance, std::vector<int> &out) {
            const int16_t *data = nullptr;
            uint32_t count      = 0;
            out.clear();
            if (!instance || !ParentsRaw(instance, &data, &count)) {
                return false;
            }
            out.assign(data, data + count);
            return true;
        }
        // Parents before children: the bones in an order where each comes after its parent.
        std::vector<int> TopologicalOrder(const std::vector<int> &parents) {
            std::vector<int> order, state(parents.size(), 0);
            for (size_t i = 0; i < parents.size(); ++i) {
                std::vector<int> chain;
                for (int b = static_cast<int>(i); b >= 0 && b < static_cast<int>(parents.size()) && state[b] == 0; b = parents[b]) {
                    state[b] = 1;
                    chain.push_back(b);
                }
                order.insert(order.end(), chain.rbegin(), chain.rend());
            }
            return order;
        }
        Quat Normalized(const Quat &q) {
            const float n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
            return n > 1e-6f ? Quat {q.x / n, q.y / n, q.z / n, q.w / n} : Quat {0, 0, 0, 1};
        }
        // The shortest rotation taking direction a to direction b.
        Quat FromTo(const float *a, const float *b) {
            const float la = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]), lb = std::sqrt(b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
            if (la < 1e-4f || lb < 1e-4f) {
                return {0, 0, 0, 1};
            }
            const float u[3] = {a[0] / la, a[1] / la, a[2] / la}, v[3] = {b[0] / lb, b[1] / lb, b[2] / lb};
            const float d = u[0] * v[0] + u[1] * v[1] + u[2] * v[2];
            if (d < -0.9999f) {
                // Opposite: half a turn about any axis across u.
                float axis[3] = {0, -u[2], u[1]};
                if (std::fabs(u[0]) > 0.9f) {
                    axis[0] = u[2];
                    axis[1] = 0;
                    axis[2] = -u[0];
                }
                const float n = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
                return {axis[0] / n, axis[1] / n, axis[2] / n, 0};
            }
            return Normalized({u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0], 1.0f + d});
        }
        // The pose arrays hold their lanes reversed: rotations (w, z, y, x), translations (-, z, y, x)
        // (checked against the rest matrices, play_as_human.md 11.6). Reading them as (w, x, y, z)
        // turned every quaternion into its inverse and broke any composition of them.
        Quat FromPose(const float *p) {
            return {p[3], p[2], p[1], p[0]};
        }
        void ToPose(const Quat &q, float *p) {
            p[0] = q.w;
            p[1] = q.z;
            p[2] = q.y;
            p[3] = q.x;
        }
        void VecFromPose(const float *t, float *v) {
            v[0] = t[3];
            v[1] = t[2];
            v[2] = t[1];
        }
        void VecToPose(const float *v, float *t) {
            t[3] = v[0];
            t[2] = v[1];
            t[1] = v[2];
        }
        // A rotation from the skeleton's rest rows (row-major, each row a rotated axis).
        Quat FromRestRows(const float *r) {
            // Column matrix m[i][j] = r[j][i] (rows of 4 floats).
            const float m00 = r[0], m01 = r[4], m02 = r[8], m10 = r[1], m11 = r[5], m12 = r[9], m20 = r[2], m21 = r[6], m22 = r[10];
            const float trace = m00 + m11 + m22;
            Quat q;
            if (trace > 0.0f) {
                const float k = std::sqrt(trace + 1.0f) * 2.0f;
                q = {(m21 - m12) / k, (m02 - m20) / k, (m10 - m01) / k, 0.25f * k};
            }
            else if (m00 > m11 && m00 > m22) {
                const float k = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
                q = {0.25f * k, (m01 + m10) / k, (m02 + m20) / k, (m21 - m12) / k};
            }
            else if (m11 > m22) {
                const float k = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
                q = {(m01 + m10) / k, 0.25f * k, (m12 + m21) / k, (m02 - m20) / k};
            }
            else {
                const float k = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
                q = {(m02 + m20) / k, (m12 + m21) / k, 0.25f * k, (m10 - m01) / k};
            }
            return q;
        }

        // World-space retarget (mode 2, play_as_human.md 11.5): each paired target bone takes the world
        // rotation of its source bone, turned by the rest correction that makes its main child point
        // as the source's (the skeletons do not rest alike: 25 degrees at the lower back, 15 at the
        // shoulders, the thumbs through an extra base bone). Unpaired target bones keep their own local
        // rotation under the retargeted parent.
        std::vector<int> gEvalSourceParents, gEvalTargetParents, gEvalSourceOrder, gEvalTargetOrder;
        std::vector<int> gEvalTargetToSource;  // by target bone: its source bone, or -1
        std::vector<int> gEvalMainChild;       // by target bone: the child its correction aims, or -1
        std::vector<Quat> gEvalCorrections;    // by target bone, worked out on the first frame
        bool gEvalCorrectionsReady = false;
        std::vector<Quat> gSourceWorld, gTargetWorld;
        std::vector<char> gEvalAllowed;
        float gWrotePelvis[4] {};       // the pelvis local we wrote last (as stored)
        uint32_t gWroteCount = 0;
        // Each paired target bone's main child direction at rest: the target's (its child's reference
        // local translation) and the source's (its paired child's), true axes, 3 a bone (0: none).
        std::vector<float> gEvalChildTarget, gEvalChildSource;
        // Limb roots (upper arms, thighs): their re-aiming turn is applied to the whole limb below them,
        // so knees, elbows and wrists keep the human's hinge (re-aiming each bone on its own twisted
        // the knees). By target bone: 1 = a limb root.
        std::vector<char> gEvalLimbRoot;
        std::vector<Quat> gTargetSwing;
        // Feet: their turn about the shin (relative to their rest) is dropped; the engine spread it over
        // the shin's twist bones, which wrung the lower leg (play_as_human.md 11.6). By target bone:
        // the rest local rotation, w = 0 for none.
        std::vector<Quat> gEvalNoTwistRest;
        int gDebugBone = -1;           // a target bone traced: what we write, what the final pose holds
        float gDebugWritten[4] {};
        uint32_t gDebugCount = 0;
        // The source's drawn pose: its agent's model-space bone matrices (*(*(agent+0x1A8)+0x4F8),
        // 4x4 row-major, rows = axes, world space), the final pose; its local pose array holds the
        // graph's raw output during the frame and its rest after (play_as_human.md 11.6).
        std::atomic<uintptr_t> gEvalSourceAgent {0};
        std::vector<float> gSourceSnapshot;  // taken on the main thread right after the source's update
        // The human's drawn matrices, taken the same way after its update: where the Na'vi's weapon is put.
        std::atomic<uintptr_t> gEvalTargetAgent {0};
        std::vector<float> gTargetSnapshot;
        std::atomic<bool> gWeaponOnHuman {false}; // retarget weaponhand on|off: the Na'vi's weapon bones on the human's
        float gSourceSnapshotHeading = 0.0f; // the source entity's heading at that moment (agent+0xA0)
        // The Na'vi's weapon bones and the human's namesakes: {source bone, target bone}. After the
        // Na'vi's update, its drawn matrices for these bones (what its weapon hangs from) are replaced by
        // the human's, scaled to the human's size, so its weapon is drawn in the human's hands.
        std::vector<std::pair<int, int>> gEvalWeaponCarriers;
        float gEvalWeaponCarrierScale = 0.62f;
        float gSourceMarkerLocal[4] = {1, 0, 0, 0}; // its marker's local rotation, as stored, from the graph output // test filter by target bone (empty: all), retarget only <words>
        std::vector<float> gSourcePositions; // the source's model-space bone positions, 3 a bone
        // The root markers. The Na'vi's pelvis is a root beside its marker, the human's hangs from
        // its marker; the Na'vi's marker (turns, root motion) is drawn over its whole model, so the
        // human's takes it and the Na'vi's other trees get it in front (play_as_human.md 11.5).
        int gEvalTargetMarker = -1, gEvalSourceMarker = -1;
        int gEvalSourceWeaponHand = -1, gEvalTargetWeaponHand = -1; // R_handWeapon in each skeleton
        // Worked out after each update from the drawn snapshots (WeaponPlaceFromDrawn): the Na'vi's weapon hand
        // in its model, and where the weapon's grip goes (the Na'vi hand's rotation at the human's hand).
        struct WeaponPlace {
            float naviModel[16];
            float place[16];
            bool valid;
        };
        WeaponPlace gWeaponPlace {};
        std::mutex gWeaponPlaceMutex;
        std::vector<int> gEvalSourceWeaponBones; // the Na'vi's weapon bones (moved away while followed)
        std::vector<int> gEvalSourceRootOf; // by source bone: its root ancestor
        int gEvalSourceFeet[2] = {-1, -1}, gEvalSourcePelvis = -1;
        Quat Rotate(const Quat &q, const float *v, float *out) {
            const Quat r = Mul(Mul(q, Quat {v[0], v[1], v[2], 0}), Conj(q));
            out[0] = r.x;
            out[1] = r.y;
            out[2] = r.z;
            return r;
        }

        // The skeleton's reference pose: *(instance+0x1490) = {entry *; u32 count}, 0x60 bytes a bone:
        // local translation, rotation, scale, then model translation, rotation, scale (lanes as the pose).
        bool ReferenceRaw(uintptr_t instance, const float **data, uint32_t *count) {
            __try {
                *data  = *reinterpret_cast<const float *const *>(instance + 0x1490);
                *count = *reinterpret_cast<const uint32_t *>(instance + 0x1498);
                return *data && *count && *count < 2048;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        struct Reference {
            std::vector<Quat> model;      // model-space rest rotation
            std::vector<float> local;     // local rest translation, true axes, 3 a bone
        };
        bool ReadReference(uintptr_t instance, Reference &out) {
            const float *data = nullptr;
            uint32_t count    = 0;
            out = {};
            if (!instance || !ReferenceRaw(instance, &data, &count)) {
                return false;
            }
            std::vector<float> copy(data, data + static_cast<size_t>(count) * 24);
            for (uint32_t b = 0; b < count; ++b) {
                const float *e = copy.data() + b * 24;
                out.model.push_back(Normalized(FromPose(e + 16)));
                float v[3];
                VecFromPose(e, v);
                out.local.insert(out.local.end(), v, v + 3);
            }
            return true;
        }

        bool FinalRaw(uintptr_t instance, const float **data, uint32_t *count) {
            __try {
                *data  = *reinterpret_cast<const float *const *>(instance + 0x2840);
                *count = *reinterpret_cast<const uint32_t *>(instance + 0x2848);
                return *data && *count && *count < 2048;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // An agent's drawn bone matrices (double-buffered: the pointer changes each frame).
        bool DrawnRaw(uintptr_t agent, const float **data, uint32_t *count) {
            __try {
                const uintptr_t state = *reinterpret_cast<const uintptr_t *>(agent + kCharState);
                const uintptr_t pose  = state ? *reinterpret_cast<const uintptr_t *>(state + kPose) : 0; // -> {float4x4 *; u32 count}
                *data                 = pose ? *reinterpret_cast<const float *const *>(pose) : nullptr;
                *count                = pose ? *reinterpret_cast<const uint32_t *>(pose + 8) : 0;
                return *data && *count && *count < 2048;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        bool CopyDrawn(uintptr_t agent, std::vector<float> &out) {
            const float *data = nullptr;
            uint32_t count    = 0;
            if (!agent || !DrawnRaw(agent, &data, &count)) {
                return false;
            }
            out.assign(data, data + static_cast<size_t>(count) * 16);
            return true;
        }

        // Chain IK retarget (retarget mode 5, play_as_human.md 11.8): each limb {upper, lower, end} in
        // both skeletons. The human's end goes where the Na'vi's is from its upper joint, scaled to the
        // limb's length; the middle joint bends in the Na'vi's plane; the end keeps its own orientation.
        struct Limb {
            int upper = -1, lower = -1, end = -1;       // target bones
            int sUpper = -1, sLower = -1, sEnd = -1;    // source bones
            bool foot = false;
            int side  = -1; // arms: 0 left, 1 right
        };
        std::atomic<float> gWeaponOnHumanScale {0.72f};
        // Two-handed weapon (retarget switch lefthand on|off): the human's left hand where the Na'vi's left hand
        // is on its weapon, from the right hand that carries the weapon, at the weapon's scale. The arm copy put
        // it where the Na'vi's longer arm reaches, off the smaller weapon (2026-12-10).
        std::atomic<bool> gLeftOnWeapon {true};
        // With the weapon in both hands, both hands (and so the weapon) moved forward and up by these (m): the
        // human's chest is deep for its size, and the left forearm went through it (retarget switch handsfwd<cm>,
        // handsup<cm>).
        std::atomic<float> gHandsForward {0.15f}, gHandsUp {0.05f};
        // When the Na'vi's weapon was last put in the human's hand (WeaponOnHumanHand): its update runs only while
        // the weapon is out. Idle without a weapon, the Na'vi's hands are close too, and the left hand was pulled
        // onto the right (2026-12-10).
        std::atomic<ULONGLONG> gWeaponInHandAt {0};
        std::vector<Limb> gEvalLimbs;
        std::vector<char> gEvalIkSkip; // by target bone: an IK-solved upper/lower segment (no re-aiming)
        std::vector<float> gTargetPositions; // the target's model positions this evaluation, 3 a bone

        float Length(const float *v) {
            return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        }

        std::atomic<bool> gIkKeepRoll {true}; // retarget switch ikroll on|off
        std::atomic<bool> gIkOn {true};
        std::atomic<bool> gIkLegs {false}; // legs keep the copied rotations: their IK rolled the right thigh 31 degrees and its skin made the dark "blade"
        std::atomic<float> gArmSpread {0.10f}; // retarget spread <metres>: the human's torso is wider than the Na'vi's
        void SolveLimbs(float *rotations, uint32_t count, const float *targetTranslations) {
            // Target model positions from the world rotations just written (root at its own translation).
            gTargetPositions.assign(static_cast<size_t>(count) * 3, 0.0f);
            for (const int b : gEvalTargetOrder) {
                const int p = gEvalTargetParents[b];
                float t[3];
                VecFromPose(targetTranslations + b * 4, t);
                float *out = gTargetPositions.data() + b * 3;
                if (p < 0) {
                    std::memcpy(out, t, sizeof(t));
                    continue;
                }
                Rotate(gTargetWorld[p], t, out);
                for (int k = 0; k < 3; ++k) {
                    out[k] += gTargetPositions[p * 3 + k];
                }
            }
            const auto sub = [](const float *a, const float *b, float *o) {
                o[0] = a[0] - b[0];
                o[1] = a[1] - b[1];
                o[2] = a[2] - b[2];
            };
            float rightTarget[3] {};
            int rightSourceHand = -1;
            // Two-handed hold: the Na'vi's hands close together; forward = from its pelvis to its hands, level.
            bool twoHanded = false;
            float forward[3] {};
            if (gLeftOnWeapon.load(std::memory_order_relaxed) && gWeaponOnHuman.load(std::memory_order_relaxed) && gEvalSourcePelvis >= 0
                && GetTickCount64() - gWeaponInHandAt.load(std::memory_order_relaxed) < 250) {
                int sl = -1, sr = -1;
                for (const Limb &limb : gEvalLimbs) {
                    if (limb.side == 0) {
                        sl = limb.sEnd;
                    }
                    else if (limb.side == 1) {
                        sr = limb.sEnd;
                    }
                }
                if (sl >= 0 && sr >= 0 && static_cast<size_t>(std::max({sl, sr, gEvalSourcePelvis}) * 3 + 2) < gSourcePositions.size()) {
                    const float *l = gSourcePositions.data() + sl * 3, *r = gSourcePositions.data() + sr * 3, *pel = gSourcePositions.data() + gEvalSourcePelvis * 3;
                    float apart[3];
                    sub(l, r, apart);
                    forward[0] = (l[0] + r[0]) * 0.5f - pel[0];
                    forward[2] = (l[2] + r[2]) * 0.5f - pel[2];
                    const float fl = std::sqrt(forward[0] * forward[0] + forward[2] * forward[2]);
                    if (Length(apart) < 0.9f && fl > 1e-3f) {
                        twoHanded = true;
                        forward[0] /= fl;
                        forward[2] /= fl;
                    }
                }
            }
            for (const Limb &limb : gEvalLimbs) {
                if (limb.upper < 0 || limb.lower < 0 || limb.end < 0 || limb.sUpper < 0 || limb.sLower < 0 || limb.sEnd < 0) {
                    continue;
                }
                if (limb.foot && !gIkLegs.load()) {
                    continue; // retarget switch iklegs off: the legs keep the copied rotations
                }
                // Lengths: the target's segment translations, the source's.
                float tl[3], te[3], sl[3], se[3];
                VecFromPose(targetTranslations + limb.lower * 4, tl);
                VecFromPose(targetTranslations + limb.end * 4, te);
                VecFromPose(gSourceTranslations.data() + limb.sLower * 4, sl);
                VecFromPose(gSourceTranslations.data() + limb.sEnd * 4, se);
                const float a = Length(tl), bl = Length(te), sa = Length(sl), sb = Length(se);
                if (a < 1e-3f || bl < 1e-3f || sa + sb < 1e-3f) {
                    continue;
                }
                const float ratio = (a + bl) / (sa + sb);
                const float *H  = gTargetPositions.data() + limb.upper * 3;
                const float *sH = gSourcePositions.data() + limb.sUpper * 3;
                const float *sK = gSourcePositions.data() + limb.sLower * 3;
                const float *sE = gSourcePositions.data() + limb.sEnd * 3;
                float T[3], P[3], d[3];
                for (int k = 0; k < 3; ++k) {
                    T[k] = H[k] + (sE[k] - sH[k]) * ratio;
                    P[k] = H[k] + (sK[k] - sH[k]) * ratio;
                }
                if (!limb.foot && gArmSpread.load() != 0.0f && gEvalTargetPelvis >= 0) {
                    // The hand moved out sideways, away from the body's middle (retarget spread <m>): the
                    // human's torso is wider than the Na'vi's, the copied direction put its hands in front.
                    const float *mid = gTargetPositions.data() + gEvalTargetPelvis * 3;
                    float side[3] = {H[0] - mid[0], 0.0f, H[2] - mid[2]};
                    const float l = std::sqrt(side[0] * side[0] + side[2] * side[2]);
                    if (l > 1e-3f) {
                        T[0] += side[0] / l * gArmSpread.load();
                        T[2] += side[2] / l * gArmSpread.load();
                        P[0] += side[0] / l * gArmSpread.load() * 0.5f;
                        P[2] += side[2] / l * gArmSpread.load() * 0.5f;
                    }
                }
                if (limb.side == 1 && twoHanded) {
                    const float f = gHandsForward.load(std::memory_order_relaxed), u = gHandsUp.load(std::memory_order_relaxed);
                    for (int k = 0; k < 3; ++k) {
                        const float move = forward[k] * f + (k == 1 ? u : 0.0f);
                        T[k] += move;
                        P[k] += move;
                    }
                }
                if (limb.side == 1) {
                    std::memcpy(rightTarget, T, sizeof(T));
                    rightSourceHand = limb.sEnd;
                }
                else if (limb.side == 0 && rightSourceHand >= 0 && twoHanded) {
                    // Both Na'vi hands close together (on the weapon): the left one kept at the same place from
                    // the right, scaled as the weapon is.
                    const float *sR = gSourcePositions.data() + rightSourceHand * 3;
                    float apart[3];
                    sub(sE, sR, apart);
                    if (Length(apart) < 0.9f) {
                        const float scale = gWeaponOnHumanScale.load(std::memory_order_relaxed);
                        for (int k = 0; k < 3; ++k) {
                            P[k] += rightTarget[k] + apart[k] * scale - T[k];
                            T[k] = rightTarget[k] + apart[k] * scale;
                        }
                    }
                }
                sub(T, H, d);
                float dist = Length(d);
                if (dist < 1e-4f) {
                    continue;
                }
                const float dir[3] = {d[0] / dist, d[1] / dist, d[2] / dist};
                dist = std::max(std::fabs(a - bl) + 1e-3f, std::min(dist, a + bl - 1e-3f));
                float pv[3];
                sub(P, H, pv);
                const float along = pv[0] * dir[0] + pv[1] * dir[1] + pv[2] * dir[2];
                for (int k = 0; k < 3; ++k) {
                    pv[k] -= dir[k] * along;
                }
                float pl = Length(pv);
                if (pl < 1e-4f) {
                    // No bend in the source: the current middle joint's side.
                    sub(gTargetPositions.data() + limb.lower * 3, H, pv);
                    const float al = pv[0] * dir[0] + pv[1] * dir[1] + pv[2] * dir[2];
                    for (int k = 0; k < 3; ++k) {
                        pv[k] -= dir[k] * al;
                    }
                    pl = Length(pv);
                    if (pl < 1e-4f) {
                        continue;
                    }
                }
                const float cosA = std::max(-1.0f, std::min(1.0f, (a * a + dist * dist - bl * bl) / (2.0f * a * dist)));
                const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
                float K[3], Tc[3];
                for (int k = 0; k < 3; ++k) {
                    K[k]  = H[k] + dir[k] * a * cosA + pv[k] / pl * a * sinA;
                    Tc[k] = H[k] + dir[k] * dist;
                }
                // Upper: its child offset turned onto H->K.
                const int parent  = gEvalTargetParents[limb.upper];
                const Quat parentWorld = parent >= 0 ? gTargetWorld[parent] : Quat {0, 0, 0, 1};
                const Quat oldUpper = gTargetWorld[limb.upper], oldLower = gTargetWorld[limb.lower];
                Quat endWorld = gTargetWorld[limb.end];
                if (gIkKeepRoll.load() && !limb.foot && static_cast<size_t>(limb.sEnd) < gSourceWorld.size() && static_cast<size_t>(limb.end) < gEvalCorrections.size()) {
                    // The hand as the Na'vi's, rest difference out (its re-aim at the middle finger turned it 14 degrees).
                    endWorld = Normalized(Mul(gSourceWorld[limb.sEnd], gEvalCorrections[limb.end]));
                    gTargetWorld[limb.end] = endWorld;
                }
                float cur[3], want[3];
                Quat upper, lower;
                const bool keepRoll = gIkKeepRoll.load() && static_cast<size_t>(std::max(limb.sUpper, limb.sLower)) < gSourceWorld.size()
                    && static_cast<size_t>(std::max(limb.upper, limb.lower)) < gEvalCorrections.size();
                if (keepRoll) {
                    // Each segment starts from the Na'vi's own orientation of that bone (its roll about the
                    // bone included, rest difference out) and takes the smallest turn onto the solved joint:
                    // the roll inherited from the shoulder's re-aim turned the arms on themselves (twist
                    // 9 degrees upper arm, 24 forearm, 55 at the upper arm's bend bone, 2026-12-09).
                    const Quat wantUpper = Normalized(Mul(gSourceWorld[limb.sUpper], gEvalCorrections[limb.upper]));
                    const Quat wantLower = Normalized(Mul(gSourceWorld[limb.sLower], gEvalCorrections[limb.lower]));
                    Rotate(wantUpper, tl, cur);
                    sub(K, H, want);
                    upper = Normalized(Mul(FromTo(cur, want), wantUpper));
                    Rotate(wantLower, te, cur);
                    sub(Tc, K, want);
                    lower = Normalized(Mul(FromTo(cur, want), wantLower));
                }
                else {
                    Rotate(oldUpper, tl, cur);
                    sub(K, H, want);
                    upper = Normalized(Mul(FromTo(cur, want), oldUpper));
                    // Lower: its old local under the new upper, then its child offset turned onto K->T.
                    lower = Normalized(Mul(upper, Mul(Conj(oldUpper), oldLower)));
                    Rotate(lower, te, cur);
                    sub(Tc, K, want);
                    lower = Normalized(Mul(FromTo(cur, want), lower));
                }
                gTargetWorld[limb.upper] = upper;
                gTargetWorld[limb.lower] = lower;
                // Locals, each in the hemisphere of the value written before.
                const auto write = [&](int bone, const Quat &local) {
                    if (!gEvalAllowed.empty() && (bone >= static_cast<int>(gEvalAllowed.size()) || !gEvalAllowed[bone])) {
                        return;
                    }
                    float *tq = rotations + bone * 4;
                    Quat q = Normalized(local);
                    const Quat before = FromPose(tq);
                    if (before.x * q.x + before.y * q.y + before.z * q.z + before.w * q.w < 0.0f) {
                        q = {-q.x, -q.y, -q.z, -q.w};
                    }
                    ToPose(q, tq);
                };
                write(limb.upper, Mul(Conj(parentWorld), upper));
                write(limb.lower, Mul(Conj(upper), lower));
                Quat endLocal = Normalized(Mul(Conj(lower), endWorld));
                if (limb.foot && static_cast<size_t>(limb.end) < gEvalNoTwistRest.size() && gEvalNoTwistRest[limb.end].w != 0.0f) {
                    const Quat rest  = gEvalNoTwistRest[limb.end];
                    const Quat dd    = Mul(endLocal, Conj(rest));
                    const Quat twist = Normalized(Quat {0.0f, dd.y, 0.0f, dd.w});
                    endLocal         = Normalized(Mul(Mul(dd, Conj(twist)), rest));
                    gTargetWorld[limb.end] = Normalized(Mul(lower, endLocal));
                }
                write(limb.end, endLocal);
            }
        }

        bool WorldRetarget(float *rotations, uint32_t count, const float *targetTranslations, uint32_t targetTranslationCount) {
            const size_t sourceCount = gSourceRotations.size() / 4;
            if (gEvalSourceParents.size() != sourceCount || gEvalTargetParents.size() != count || gEvalTargetToSource.size() != count
                || gSourceTranslations.size() / 4 != sourceCount || !targetTranslations || targetTranslationCount != count || gEvalCorrections.size() != count) {
                static uint32_t refused = 0;
                if (refused++ % 600 == 0) {
                    Core::Trace("retarget: world refused: source %zu, parents %zu/%zu, target %u, map %zu, translations %zu/%u, corrections %zu", sourceCount, gEvalSourceParents.size(),
                        gEvalTargetParents.size(), count, gEvalTargetToSource.size(), gSourceTranslations.size() / 4, targetTranslationCount, gEvalCorrections.size());
                }
                return false;
            }
            // The source's drawn pose, relative to its marker, the marker's own rotation in front.
            // The snapshot taken after the source's own update (RetargetAfterUpdate): read here, on the
            // evaluation thread, the matrices were sometimes half written, and a bone jumped for a frame.
            const std::vector<float> &sourceDrawn = gSourceSnapshot; // both under gEvalMutex: read in place
            if (gEvalSourceMarker < 0 || sourceDrawn.size() / 16 != sourceCount) {
                static uint32_t refused = 0;
                if (refused++ % 600 == 0) {
                    Core::Trace("retarget: world refused: marker %d, agent %p, drawn %zu, source %zu", gEvalSourceMarker, reinterpret_cast<void *>(gEvalSourceAgent.load()), sourceDrawn.size() / 16, sourceCount);
                }
                return false;
            }
            // Rotations relative to the source entity (its heading), so whatever turns the drawn body
            // away from the entity (the aim with a weapon out, root motion) is kept; the marker's graph
            // output missed the aim, and the human faced the entity's way (play_as_human.md 11.6).
            const float *pm = sourceDrawn.data() + gEvalSourceMarker * 16;
            float entityRows[16] {};
            {
                const float c = std::cos(gSourceSnapshotHeading), sn = std::sin(gSourceSnapshotHeading);
                const float rows[16] = {c, 0, -sn, 0, 0, 1, 0, 0, sn, 0, c, 0, 0, 0, 0, 1};
                std::memcpy(entityRows, rows, sizeof(rows));
            }
            [[maybe_unused]] const Quat entityRot = Normalized(FromRestRows(entityRows));
            const Quat markerRot = Normalized(FromRestRows(pm)); // positions stay in the marker's frame
            gSourceWorld.assign(sourceCount, Quat {0, 0, 0, 1});
            gSourcePositions.assign(sourceCount * 3, 0.0f);
            for (size_t b = 0; b < sourceCount; ++b) {
                const float *m = sourceDrawn.data() + b * 16;
                // Relative to the drawn marker (same snapshot): the entity heading read beside it was
                // from another moment when turning fast, and the whole human jumped 55 degrees.
                gSourceWorld[b] = Normalized(Mul(Conj(markerRot), FromRestRows(m)));
                const float d[3] = {m[12] - pm[12], m[13] - pm[13], m[14] - pm[14]};
                Rotate(Conj(markerRot), d, gSourcePositions.data() + b * 3); // in the marker's frame
            }
            gTargetWorld.assign(count, Quat {0, 0, 0, 1});
            gTargetSwing.assign(count, Quat {0, 0, 0, 1});
            for (const int b : gEvalTargetOrder) {
                const int p       = gEvalTargetParents[b];
                const Quat parent = p >= 0 ? gTargetWorld[p] : Quat {0, 0, 0, 1};
                int s             = gEvalTargetToSource[b];
                float *tq         = rotations + b * 4;
                if (!gEvalAllowed.empty() && (b >= static_cast<int>(gEvalAllowed.size()) || !gEvalAllowed[b])) {
                    s = -1;
                }
                if (s < 0) {
                    gTargetWorld[b] = Mul(parent, Normalized(FromPose(tq)));
                    gTargetSwing[b] = (p >= 0 && static_cast<size_t>(p) < gTargetSwing.size()) ? gTargetSwing[p] : Quat {0, 0, 0, 1};
                    continue;
                }
                // The source's marker is drawn over its whole model, the pelvis (a root of its own)
                // included: bones outside the marker's tree get it in front.
                const Quat sourceWorld = gSourceWorld[s];
                // The source's motion from its rest, on the target's rest: at rest, the target is at rest.
                // Styles (retarget mode): 2 directions (re-aimed limbs and trunk), 3 rest motion only,
                // 4 plain world copy.
                Quat world = gRetargetMode == 4 ? sourceWorld : Normalized(Mul(sourceWorld, gEvalCorrections[b]));
                // The limb's turn from its root, inherited down the limb.
                const Quat inherited = (p >= 0 && static_cast<size_t>(p) < gTargetSwing.size()) ? gTargetSwing[p] : Quat {0, 0, 0, 1};
                const bool ikLimb   = gRetargetMode == 5 && static_cast<size_t>(b) < gEvalIkSkip.size() && gEvalIkSkip[b];
                const bool limbRoot = (gRetargetMode == 2 || gRetargetMode == 5) && !ikLimb && static_cast<size_t>(b) < gEvalLimbRoot.size() && gEvalLimbRoot[b];
                // A re-aimed bone starts again from the source's pose and takes its own turn only: stacking
                // its parents' turns on top made the bone's roll grow down the limb, and the human's
                // bones turned up to 30 degrees more than the Na'vi's as soon as the pose moved.
                gTargetSwing[b] = limbRoot ? Quat {0, 0, 0, 1} : inherited;
                if (!limbRoot) {
                    world = Normalized(Mul(inherited, world));
                }
                if (limbRoot && static_cast<size_t>(b * 3 + 2) < gEvalChildTarget.size()) {
                    const float *ct = gEvalChildTarget.data() + b * 3, *cs = gEvalChildSource.data() + b * 3;
                    if (ct[0] * ct[0] + ct[1] * ct[1] + ct[2] * ct[2] > 1e-6f && cs[0] * cs[0] + cs[1] * cs[1] + cs[2] * cs[2] > 1e-6f) {
                        float dt[3], dn[3];
                        Rotate(world, ct, dt);
                        Rotate(sourceWorld, cs, dn);
                        const Quat swing = FromTo(dt, dn);
                        world = Normalized(Mul(swing, world));
                        gTargetSwing[b] = swing;
                    }
                }
                Quat local = Normalized(Mul(Conj(parent), world));
                if (static_cast<size_t>(b) < gEvalNoTwistRest.size() && gEvalNoTwistRest[b].w != 0.0f) {
                    // local = d * rest (d in the shin's frame); d's twist about the shin's axis (y) dropped.
                    const Quat rest = gEvalNoTwistRest[b];
                    const Quat d    = Mul(local, Conj(rest));
                    const Quat twist = Normalized(Quat {0.0f, d.y, 0.0f, d.w});
                    local            = Normalized(Mul(Mul(d, Conj(twist)), rest));
                    world            = Normalized(Mul(parent, local));
                }
                // Same hemisphere as the value the game had for this bone (its graph output): q and -q are
                // one rotation, but the engine blends and splits these quaternions (twist bones) and a sign
                // flip spun the bone a whole turn. Our values flipped sign with the source heading past
                // +-120 degrees (the matrix-to-quaternion branch), and head, shoulders, legs jumped.
                {
                    const Quat before = FromPose(tq);
                    if (before.x * local.x + before.y * local.y + before.z * local.z + before.w * local.w < 0.0f) {
                        local = {-local.x, -local.y, -local.z, -local.w};
                    }
                }
                ToPose(local, tq);
                if (b == gEvalTargetPelvis) {
                    std::memcpy(gWrotePelvis, tq, sizeof(gWrotePelvis));
                    ++gWroteCount;
                }
                if (b == gDebugBone) {
                    std::memcpy(gDebugWritten, tq, sizeof(gDebugWritten));
                }
                gTargetWorld[b] = world;
            }
            if (gRetargetMode == 5) {
                if (gIkOn.load()) {
                    SolveLimbs(rotations, count, targetTranslations);
                }
            }
            return true;
        }

        // Under gEvalMutex.
        void CaptureSource(uintptr_t instance) {
            float *rotations = nullptr;
            uint32_t count   = 0;
            float *sourceTranslations = nullptr;
            uint32_t sourceTranslationCount = 0;
            if (instance == gSourceInstance && TranslationsOf(instance, &sourceTranslations, &sourceTranslationCount)) {
                gSourceTranslations.assign(sourceTranslations, sourceTranslations + sourceTranslationCount * 4);
            }
            if (instance == gSourceInstance && RotationsOf(instance, &rotations, &count)) {
                gSourceRotations.assign(rotations, rotations + count * 4);
            }
        }

        // The held weapon on the human's hand (retarget switch weaponhand): the weapon is a child animation
        // instance whose root bone holds its world placement, written by its owner's evaluation from the
        // owner's sub-poses (docs/re/weapon_render_attach.md). Its root is re-expressed from the Na'vi's
        // R_handWeapon to the human's, at the human's size, once the child has evaluated.
        std::atomic<bool> gWeaponGrip {false};
        std::atomic<bool> gWeaponPalette {false}; // retarget switch weaponpal
        int gWeaponMainSource = -1; // the Na'vi's C_weaponAttachmentWorld
        int gWeaponBackSource[2] = {-1, -1}; // its C_weaponMain, C_weaponAttachmentChest
        int gWeaponChestSource = -1, gWeaponChestTarget = -1;
        std::atomic<bool> gWeaponByHand {true}; // retarget switch weaponbyhand: the weapon root placed from the hands, not the chests
        std::atomic<bool> gGripWrite {false}; // retarget switch gripwrite
        std::atomic<uintptr_t> gFollowTarget {0}, gFollowSource {0}; // client agents
        // The weapon hand's rest axes from the Na'vi's to the human's (rows of conj(Qn) * Qh, rotation only): the
        // two skeletons' R_handWeapon bones are not oriented alike, and the grip measured in the Na'vi's hand
        // turned the weapon in the human's (2026-12-10). retarget switch weaponfix on|off.
        float gWeaponHandFix[16] {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        std::atomic<bool> gWeaponHandFixValid {false};
        std::atomic<bool> gWeaponHandFixOn {true};
        std::atomic<int> gStepLog {0};
        uintptr_t gGripChildren[8] {};
        int gGripChildCount = 0;
        void CollectGripChildren(uintptr_t owner) {
            int n = 0;
            __try {
                // The owner's sub-poses, filled by its graph (instance+0x1500, 0x860 each; read right after
                // the graph, they are gone after the evaluation): the link at +0x2D8 holds the child at +0x10.
                const uint64_t *raw = reinterpret_cast<const uint64_t *>(owner + 0x1500);
                static ULONGLONG at = 0;
                if (GetTickCount64() - at > 3000) {
                    at = GetTickCount64();
                    Core::Trace("retarget: weapon grip: sub-pose list %llx %llx %llx %llx", raw[0], raw[1], raw[2], raw[3]);
                }
                const bool shifted = raw[0] == 0 && raw[2] != 0;
                const uintptr_t list = static_cast<uintptr_t>(shifted ? raw[2] : raw[0]);
                const uint32_t count = static_cast<uint32_t>(shifted ? raw[3] : raw[1]);
                for (uint32_t i = 0; list && i < count && i < 16 && n < 8; ++i) {
                    const uintptr_t link = *reinterpret_cast<const uintptr_t *>(list + i * 0x860 + 0x2D8);
                    const uintptr_t child = link ? *reinterpret_cast<const uintptr_t *>(link + 0x10) : 0;
                    if (child) {
                        gGripChildren[n++] = child;
                    }
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
            gGripChildCount = n;
        }
        // The weapon's instance found by place: a small skeleton (<= 16 bones) whose root's local translation
        // (its world placement, sector frame) lies within 1.5 m of the Na'vi's drawn R_handWeapon.
        bool NearNaviHand(uintptr_t instance, const float *hand, float *rootOut, uint32_t *bonesOut) {
            __try {
                const float *t = *reinterpret_cast<const float *const *>(instance + 0x1410);
                const uint32_t n = *reinterpret_cast<const uint32_t *>(instance + 0x1418);
                if (!t || n < 2 || n > 16) {
                    return false;
                }
                float v[3];
                VecFromPose(t, v);
                const float dx = v[0] - hand[12], dy = v[1] - hand[13], dz = v[2] - hand[14];
                rootOut[0] = v[0], rootOut[1] = v[1], rootOut[2] = v[2];
                *bonesOut = n;
                return dx * dx + dy * dy + dz * dz < 1.5f * 1.5f;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        struct GripRigid {
            Quat q;
            float p[3];
        };
        GripRigid GripCompose(const GripRigid &a, const GripRigid &b) {
            GripRigid r {Normalized(Mul(a.q, b.q)), {}};
            float t[3];
            Rotate(a.q, b.p, t);
            for (int c = 0; c < 3; ++c) {
                r.p[c] = a.p[c] + t[c];
            }
            return r;
        }
        GripRigid GripInverse(const GripRigid &x) {
            GripRigid r {Conj(x.q), {}};
            float t[3];
            Rotate(r.q, x.p, t);
            r.p[0] = -t[0], r.p[1] = -t[1], r.p[2] = -t[2];
            return r;
        }
        GripRigid GripFromRows(const float *m) {
            return {Normalized(FromRestRows(m)), {m[12], m[13], m[14]}};
        }
        void RowsFromQuat(const Quat &q, float *r);
        uint32_t gGripApplied = 0;
        void GripOnHuman(uintptr_t child, const float *naviHand, const float *humanHand, float scale) {
            __try {
                float *rows = *reinterpret_cast<float *const *>(child + 0x2840);
                const uint32_t count = *reinterpret_cast<const uint32_t *>(child + 0x2848);
                if (!rows || !count || count > 64) {
                    return;
                }
                float *lt = *reinterpret_cast<float *const *>(child + 0x1410);
                float *lr = *reinterpret_cast<float *const *>(child + 0x1420);
                float *ls = *reinterpret_cast<float *const *>(child + 0x1430);
                if (!lt || !lr) {
                    return;
                }
                GripRigid w {Normalized(FromPose(lr)), {}};
                VecFromPose(lt, w.p);
                const GripRigid nh = GripFromRows(naviHand), hh = GripFromRows(humanHand);
                static ULONGLONG at = 0;
                if (GetTickCount64() - at > 3000) {
                    at = GetTickCount64();
                    Core::Trace("retarget: weapon grip: child %p (%u bones) root %.2f %.2f %.2f, Na'vi hand %.2f %.2f %.2f, human hand %.2f %.2f %.2f", reinterpret_cast<void *>(child), count,
                        w.p[0], w.p[1], w.p[2], nh.p[0], nh.p[1], nh.p[2], hh.p[0], hh.p[1], hh.p[2]);
                }
                if (!gGripWrite.load()) {
                    return;
                }
                GripRigid rel = GripCompose(GripInverse(nh), w);
                rel.p[0] *= scale, rel.p[1] *= scale, rel.p[2] *= scale;
                const GripRigid out = GripCompose(hh, rel);
                float r[16] {};
                RowsFromQuat(out.q, r);
                for (int k = 0; k < 12; ++k) {
                    if (k % 4 != 3) {
                        rows[k] = r[k] * scale;
                    }
                }
                rows[12] = out.p[0], rows[13] = out.p[1], rows[14] = out.p[2];
                ToPose(out.q, lr);
                VecToPose(out.p, lt);
                if (ls) {
                    ls[1] = ls[2] = ls[3] = scale;
                }
                ++gGripApplied;
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        // Test (retarget switch wlift<mode>): the Na'vi's C_weaponAttachmentWorld moved 1 m after its whole evaluation:
        // 1 final row +y, 2 final row +z, 3 local translation +y, 4 local +z.
        std::atomic<int> gWeaponLiftTest {0};
        void LiftWeaponRoot(uintptr_t instance, int bone, int mode) {
            __try {
                if (mode <= 2) {
                    float *rows = *reinterpret_cast<float *const *>(instance + 0x2840);
                    const uint32_t n = *reinterpret_cast<const uint32_t *>(instance + 0x2848);
                    if (rows && static_cast<uint32_t>(bone) < n) {
                        rows[bone * 20 + (mode == 1 ? 13 : 14)] += 1.0f;
                    }
                }
                else {
                    float *t = *reinterpret_cast<float *const *>(instance + 0x1410);
                    const uint32_t n = *reinterpret_cast<const uint32_t *>(instance + 0x1418);
                    if (t && static_cast<uint32_t>(bone) < n) {
                        float v[3];
                        VecFromPose(t + bone * 4, v);
                        v[mode == 3 ? 1 : 2] += 1.0f;
                        VecToPose(v, t + bone * 4);
                    }
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        // The held weapon on the human (retarget switch weaponhand): the Na'vi's weapon is drawn from its
        // C_weaponAttachmentWorld as left by its whole evaluation (graph, IK, aim), so that root's final row is
        // rewritten once the evaluation is done: the weapon keeps its place relative to the Na'vi's R_handWeapon,
        // moved onto the human's and at its size. Hands are taken in the Na'vi's model space from last frame's
        // drawn matrices (sector frame), where both bodies move together.
        std::atomic<bool> gWeaponFinal {false}; // retarget switch weaponfinal
        GripRigid gWeaponWrittenPrev {};
        bool gWeaponWrittenValid = false;
        GripRigid UnscaledRows(const float *m) {
            float r[16];
            std::memcpy(r, m, sizeof(r));
            for (int row = 0; row < 3; ++row) {
                const float l = std::sqrt(r[row * 4] * r[row * 4] + r[row * 4 + 1] * r[row * 4 + 1] + r[row * 4 + 2] * r[row * 4 + 2]);
                if (l > 1e-6f) {
                    r[row * 4] /= l, r[row * 4 + 1] /= l, r[row * 4 + 2] /= l;
                }
            }
            return GripFromRows(r);
        }
        void PlaceWeaponFinal(uintptr_t instance, int wb, const float *naviDrawn, const float *humanDrawn, const float *rootDrawn, float scale) {
            __try {
                float *rows = *reinterpret_cast<float *const *>(instance + 0x2840);
                const uint32_t n = *reinterpret_cast<const uint32_t *>(instance + 0x2848);
                if (!rows || static_cast<uint32_t>(wb) >= n) {
                    return;
                }
                float *row = rows + wb * 20;
                const GripRigid now = UnscaledRows(row);
                if (gWeaponWrittenValid) {
                    // The model's frame in the sector: last frame's drawn root over the row we wrote then.
                    const GripRigid world = GripCompose(UnscaledRows(rootDrawn), GripInverse(gWeaponWrittenPrev));
                    const GripRigid toModel = GripInverse(world);
                    const GripRigid naviHand = GripCompose(toModel, UnscaledRows(naviDrawn)), humanHand = GripCompose(toModel, UnscaledRows(humanDrawn));
                    GripRigid rel = GripCompose(GripInverse(naviHand), now);
                    rel.p[0] *= scale, rel.p[1] *= scale, rel.p[2] *= scale;
                    const GripRigid wanted = GripCompose(humanHand, rel);
                    float r[16] {};
                    RowsFromQuat(wanted.q, r);
                    for (int k = 0; k < 12; ++k) {
                        if (k % 4 != 3) {
                            row[k] = r[k] * scale;
                        }
                    }
                    row[12] = wanted.p[0], row[13] = wanted.p[1], row[14] = wanted.p[2];
                    gWeaponWrittenPrev = wanted;
                    ++gGripApplied;
                }
                else {
                    gWeaponWrittenPrev  = now;
                    gWeaponWrittenValid = true;
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        void __fastcall EvalHook(uintptr_t instance, uintptr_t frame, uintptr_t a3, uintptr_t a4) {
            Eval_original(instance, frame, a3, a4);
            NoteSeen(instance);
            // Only the source and the target are ours (and every instance while the grip test runs): the other
            // instances of the world leave without the lock.
            if (instance != gSourceInstance.load(std::memory_order_relaxed) && instance != gTargetInstance.load(std::memory_order_relaxed) && !gWeaponGrip.load(std::memory_order_relaxed)) {
                return;
            }
            std::lock_guard lock(gEvalMutex);
            if (gWeaponOnHuman.load() && gWeaponFinal.load() && gFollowSource.load() && instance == gSourceInstance) {
                const int wb = gWeaponMainSource, sh = gEvalSourceWeaponHand, th = gEvalTargetWeaponHand;
                const size_t nCount = gSourceSnapshot.size() / 16, hCount = gTargetSnapshot.size() / 16;
                if (wb >= 0 && sh >= 0 && th >= 0 && static_cast<size_t>(std::max(wb, sh)) < nCount && static_cast<size_t>(th) < hCount) {
                    PlaceWeaponFinal(instance, wb, gSourceSnapshot.data() + sh * 16, gTargetSnapshot.data() + th * 16, gSourceSnapshot.data() + wb * 16, gWeaponOnHumanScale.load());
                }
            }
            else if (!gWeaponOnHuman.load() || !gWeaponFinal.load()) {
                gWeaponWrittenValid = false;
            }
            if (const int mode = gWeaponLiftTest.load(); mode > 0 && instance == gSourceInstance && gWeaponMainSource >= 0) {
                LiftWeaponRoot(instance, gWeaponMainSource, mode);
            }
            if (gWeaponOnHuman.load() && gWeaponGrip.load() && gFollowSource.load()) {
                if (instance != gSourceInstance && instance != gTargetInstance && gGripChildCount < 8) {
                    const int sh = gEvalSourceWeaponHand;
                    bool known = false;
                    for (int i = 0; i < gGripChildCount; ++i) {
                        known = known || gGripChildren[i] == instance;
                    }
                    float root[3] {};
                    uint32_t bones = 0;
                    static ULONGLONG listAt = 0;
                    static uintptr_t listed[64] {};
                    static int listedCount = 0;
                    if (GetTickCount64() - listAt > 10000) {
                        listAt = GetTickCount64();
                        listedCount = 0;
                        if (sh >= 0 && static_cast<size_t>(sh) < gSourceSnapshot.size() / 16) {
                            const float *h = gSourceSnapshot.data() + sh * 16;
                            Core::Trace("retarget: weapon grip: Na'vi hand drawn at %.2f %.2f %.2f", h[12], h[13], h[14]);
                        }
                    }
                    bool wasListed = false;
                    for (int i = 0; i < listedCount; ++i) {
                        wasListed = wasListed || listed[i] == instance;
                    }
                    if (!wasListed && listedCount < 64 && sh >= 0 && static_cast<size_t>(sh) < gSourceSnapshot.size() / 16) {
                        listed[listedCount++] = instance;
                        const bool nearHand = NearNaviHand(instance, gSourceSnapshot.data() + sh * 16, root, &bones);
                        if (bones) {
                            Core::Trace("retarget: weapon grip: small instance %p (%u bones) root %.2f %.2f %.2f%s", reinterpret_cast<void *>(instance), bones, root[0], root[1], root[2], nearHand ? " NEAR" : "");
                        }
                    }
                    if (!known && sh >= 0 && static_cast<size_t>(sh) < gSourceSnapshot.size() / 16 && NearNaviHand(instance, gSourceSnapshot.data() + sh * 16, root, &bones)) {
                        gGripChildren[gGripChildCount++] = instance;
                        Core::Trace("retarget: weapon grip: instance %p (%u bones) at %.2f %.2f %.2f, by the Na'vi's hand", reinterpret_cast<void *>(instance), bones, root[0], root[1], root[2]);
                    }
                }
                if (instance != gSourceInstance) {
                    const int sh = gEvalSourceWeaponHand, th = gEvalTargetWeaponHand;
                    for (int i = 0; i < gGripChildCount; ++i) {
                        if (gGripChildren[i] == instance && sh >= 0 && th >= 0 && static_cast<size_t>(sh) < gSourceSnapshot.size() / 16
                            && static_cast<size_t>(th) < gTargetSnapshot.size() / 16) {
                            GripOnHuman(instance, gSourceSnapshot.data() + sh * 16, gTargetSnapshot.data() + th * 16, gWeaponOnHumanScale.load());
                        }
                    }
                }
                static ULONGLONG gripAt = 0;
                if (GetTickCount64() - gripAt > 3000) {
                    gripAt = GetTickCount64();
                    Core::Trace("retarget: weapon grip: %d children, %u placed, hands %d/%d", gGripChildCount, gGripApplied, gEvalSourceWeaponHand, gEvalTargetWeaponHand);
                }
            }
            // The source's pose once its whole evaluation is done (graph, then its post-processing:
            // IK, look-at, corrective layers): its graph output alone is not the pose it is drawn
            // in, and copying that bent the human about (play_as_human.md 11.6).
            if (instance == gTargetInstance && gDebugBone >= 0 && ++gDebugCount % 120 == 0) {
                // The final local pose (+0x2840: 0x50 a bone, 4x4 rows then scale) against what we wrote.
                const float *final = nullptr;
                uint32_t finalCount = 0;
                float now[4] {};
                float *rotations = nullptr;
                uint32_t count = 0;
                if (RotationsOf(instance, &rotations, &count) && gDebugBone < static_cast<int>(count)) {
                    std::memcpy(now, rotations + gDebugBone * 4, sizeof(now));
                }
                if (FinalRaw(instance, &final, &finalCount) && gDebugBone < static_cast<int>(finalCount)) {
                    float rows[16];
                    std::memcpy(rows, final + gDebugBone * 20, sizeof(rows));
                    Quat q = Normalized(FromRestRows(rows));
                    Core::Trace("retarget debug bone %d: wrote (w %.3f z %.3f y %.3f x %.3f), array now (%.3f %.3f %.3f %.3f), final (w %.3f x %.3f y %.3f z %.3f)", gDebugBone,
                        gDebugWritten[0], gDebugWritten[1], gDebugWritten[2], gDebugWritten[3], now[0], now[1], now[2], now[3], q.w, q.x, q.y, q.z);
                }
            }
        }

        std::atomic<uintptr_t> gServerTarget {0}, gServerSource {0};
        std::atomic<bool> gSideBySide {false}; // test: the Na'vi shown, the human beside it
        std::atomic<float> gYawOffset {0.0f};    // test: the human turned this much from the Na'vi (radians)
        std::atomic<bool> gRebuildDrawn {false};  // retarget rebuild on|off
        std::atomic<bool> gNoNpcWeapon {false};   // retarget noweapon on|off (off: the NPC's weapon kept)
        std::atomic<bool> gHideSourceWeapon {false}; // the Na'vi's carried weapon sent away while followed
        std::atomic<int> gWeaponBoneTest {-1};
        std::atomic<bool> gServerFollow {false};     // retarget server on|off: the human's server agent placed on us
        std::atomic<bool> gHoldAim {true};          // retarget aim on|off: the NPC's aim/look vectors held ahead

        constexpr uintptr_t kGraphEvalRva   = 0x18CDDC0; // (graph, context, pose = instance+0x11F0, ...)
        constexpr uint8_t kGraphEvalStart[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x48, 0x08, 0x55, 0x53, 0x41, 0x56};
        constexpr uintptr_t kInstancePose   = 0x11F0;
        using GraphEval_t                   = char(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        GraphEval_t GraphEval_original      = nullptr;
        void ApplyAfterGraph(uintptr_t instance);
        // The human's outfit: an attached instance (the first child in *(human instance+0x2D0)) with its
        // own skeleton (900 bones) sharing 19 upper-body bones with the body (C_spine_03 its root, spine,
        // shoulders, upper arms, neck, head). It kept the NPC's own pose for them: the vest and shoulders
        // stood off the retargeted body, more or less with the heading (2026-12-09). They are set from the
        // human's drawn model each time the outfit is evaluated (retarget switch outfit on|off).
        std::atomic<bool> gOutfitFollow {false};
        std::atomic<uintptr_t> gOutfitInstance {0};
        uintptr_t gOutfitFor = 0;
        std::vector<std::pair<int, int>> gOutfitPairs; // {outfit bone, human bone}, outfit parents first
        std::vector<int> gOutfitParents;
        std::vector<float> gTargetModel; // the human's model matrices (RebuildDrawn), 16 a bone
        void FindOutfit(uintptr_t human);
        void ApplyOutfit(uintptr_t instance);

        char __fastcall GraphEvalHook(uintptr_t graph, uintptr_t context, uintptr_t pose, uintptr_t a4, uintptr_t a5) {
            const char result = GraphEval_original(graph, context, pose, a4, a5);
            if (pose > kInstancePose) {
                ApplyAfterGraph(pose - kInstancePose);
            }
            return result;
        }

        // The Na'vi's weapon carrier bones (hands, chest, back) set in its graph output so that each lands on
        // the human's bone of that name (both drawn snapshots, last frame): the weapon entity hangs from the
        // Na'vi's pose (sending these bones away moved it; their drawn matrices did not, play_as_human.md 11.9).
        int PlaceCarriers(const std::pair<int, int> *carriers, size_t carrierCount, float *rotations, uint32_t rotationCount, float *translations, uint32_t translationCount, size_t naviBones,
            size_t humanBones);
        [[maybe_unused]] bool PlaceWeaponOnHuman(uintptr_t instance) {
            float *rotations = nullptr, *translations = nullptr;
            uint32_t rotationCount = 0, translationCount = 0;
            const size_t naviBones = gSourceSnapshot.size() / 16, humanBones = gTargetSnapshot.size() / 16;
            if (gEvalWeaponCarriers.empty() || !naviBones || !humanBones || !RotationsOf(instance, &rotations, &rotationCount)
                || !TranslationsOf(instance, &translations, &translationCount) || gEvalSourceParents.size() != rotationCount) {
                return false;
            }
            // Parents first: a carrier under another carrier takes its parent's new place.
            std::vector<std::pair<int, int>> carriers = gEvalWeaponCarriers;
            std::vector<int> rank(gEvalSourceParents.size(), 0);
            for (size_t i = 0; i < gEvalSourceOrder.size(); ++i) {
                if (gEvalSourceOrder[i] >= 0 && static_cast<size_t>(gEvalSourceOrder[i]) < rank.size()) {
                    rank[gEvalSourceOrder[i]] = static_cast<int>(i);
                }
            }
            std::sort(carriers.begin(), carriers.end(), [&](const auto &x, const auto &y) {
                return rank[x.first] < rank[y.first];
            });
            const int placedCount = PlaceCarriers(carriers.data(), carriers.size(), rotations, rotationCount, translations, translationCount, naviBones, humanBones);
            static uint32_t logged = 0;
            if (logged++ % 1800 == 0) {
                Core::Trace("retarget: weapon carriers put on the human's (%d bones)", placedCount);
            }
            return placedCount > 0;
        }

        int PlaceCarriers(const std::pair<int, int> *carriers, size_t carrierCount, float *rotations, uint32_t rotationCount, float *translations, uint32_t translationCount, size_t naviBones,
            size_t humanBones) {
            struct Placed {
                int bone;
                Quat q;
                float p[3];
            };
            Placed placed[16];
            int placedCount = 0;
            __try {
                for (size_t c = 0; c < carrierCount; ++c) {
                    const int sb = carriers[c].first, tb = carriers[c].second;
                    if (sb < 0 || static_cast<uint32_t>(sb) >= rotationCount || static_cast<uint32_t>(sb) >= translationCount || tb < 0 || static_cast<size_t>(tb) >= humanBones) {
                        continue;
                    }
                    const int parent = gEvalSourceParents[sb];
                    if (parent < 0 || static_cast<size_t>(parent) >= naviBones) {
                        continue;
                    }
                    Quat parentQ {};
                    float parentP[3] {};
                    bool found = false;
                    for (int i = 0; i < placedCount; ++i) {
                        if (placed[i].bone == parent) {
                            parentQ = placed[i].q;
                            std::memcpy(parentP, placed[i].p, sizeof(parentP));
                            found = true;
                        }
                    }
                    if (!found) {
                        const float *m = gSourceSnapshot.data() + parent * 16;
                        parentQ        = Normalized(FromRestRows(m));
                        parentP[0] = m[12], parentP[1] = m[13], parentP[2] = m[14];
                    }
                    const float *h = gTargetSnapshot.data() + tb * 16;
                    const Quat wanted = Normalized(FromRestRows(h));
                    const float d[3] = {h[12] - parentP[0], h[13] - parentP[1], h[14] - parentP[2]};
                    float local[3] {};
                    Rotate(Conj(parentQ), d, local);
                    Quat q = Normalized(Mul(Conj(parentQ), wanted));
                    float *tq = rotations + sb * 4;
                    const Quat before = FromPose(tq);
                    if (before.x * q.x + before.y * q.y + before.z * q.z + before.w * q.w < 0.0f) {
                        q = {-q.x, -q.y, -q.z, -q.w};
                    }
                    ToPose(q, tq);
                    VecToPose(local, translations + sb * 4);
                    if (placedCount < 16) {
                        placed[placedCount++] = {sb, wanted, {h[12], h[13], h[14]}};
                    }
                }
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
            return placedCount;
        }

        // The player's weapon hangs from the Na'vi's C_weaponAttachmentWorld, a root bone of its graph output
        // (lifting it lifted the weapon, the Na'vi's hands following by IK; no other weapon bone moved it).
        // It is put where the human's chest carries it, relative to the chest as on the Na'vi and nearer by
        // the human's scale, so the weapon (the player's own, with its mods) is drawn on the human.
        // Rigid transforms, world = parent o local; the drawn matrices (sector frame) are last frame's.
        struct Rigid {
            Quat q;
            float p[3];
        };
        Rigid Compose(const Rigid &parent, const Rigid &local) {
            Rigid r {Normalized(Mul(parent.q, local.q)), {}};
            float t[3];
            Rotate(parent.q, local.p, t);
            for (int c = 0; c < 3; ++c) {
                r.p[c] = parent.p[c] + t[c];
            }
            return r;
        }
        Rigid Inverse(const Rigid &x) {
            Rigid r {Conj(x.q), {}};
            float t[3];
            Rotate(r.q, x.p, t);
            r.p[0] = -t[0], r.p[1] = -t[1], r.p[2] = -t[2];
            return r;
        }
        Rigid FromDrawn(const float *m) {
            return {Normalized(FromRestRows(m)), {m[12], m[13], m[14]}};
        }
        Rigid gWeaponLastLocal {};
        bool gWeaponHasLast = false;

        bool PlaceWeaponMain(uintptr_t instance) {
            const bool byHand = gWeaponByHand.load() && gEvalSourceWeaponHand >= 0 && gEvalTargetWeaponHand >= 0;
            const int wb = gWeaponMainSource, cs = byHand ? gEvalSourceWeaponHand : gWeaponChestSource, ct = byHand ? gEvalTargetWeaponHand : gWeaponChestTarget;
            const size_t nCount = gSourceSnapshot.size() / 16, hCount = gTargetSnapshot.size() / 16;
            float *rotations = nullptr, *translations = nullptr, *scales = nullptr;
            uint32_t rc = 0, tc = 0, sc = 0;
            if (wb < 0 || cs < 0 || ct < 0 || static_cast<size_t>(std::max(wb, cs)) >= nCount || static_cast<size_t>(ct) >= hCount || !RotationsOf(instance, &rotations, &rc)
                || !TranslationsOf(instance, &translations, &tc) || static_cast<uint32_t>(wb) >= rc || static_cast<uint32_t>(wb) >= tc) {
                return false;
            }
            __try {
                Rigid now {Normalized(FromPose(rotations + wb * 4)), {}};
                VecFromPose(translations + wb * 4, now.p);
                // The root's frame in the sector: last frame's drawn bone over what its local was then.
                const Rigid drawn = FromDrawn(gSourceSnapshot.data() + wb * 16);
                const Rigid frame = Compose(drawn, Inverse(gWeaponHasLast ? gWeaponLastLocal : now));
                const Rigid naviChest = FromDrawn(gSourceSnapshot.data() + cs * 16), humanChest = FromDrawn(gTargetSnapshot.data() + ct * 16);
                Rigid rel = Compose(Inverse(naviChest), Compose(frame, now));
                const float scale = gWeaponOnHumanScale.load();
                rel.p[0] *= scale, rel.p[1] *= scale, rel.p[2] *= scale;
                const Rigid wanted = Compose(Inverse(frame), Compose(humanChest, rel));
                ToPose(wanted.q, rotations + wb * 4);
                VecToPose(wanted.p, translations + wb * 4);
                gWeaponLastLocal = wanted;
                gWeaponHasLast   = true;
                if (ScalesOf(instance, &scales, &sc) && static_cast<uint32_t>(wb) < sc) {
                    float *sv = scales + wb * 4;
                    sv[1] = sv[2] = sv[3] = scale;
                }
                static ULONGLONG at = 0;
                const ULONGLONG t = GetTickCount64();
                if (t - at > 3000) {
                    at = t;
                    Core::Trace("retarget: weapon root: local %.2f %.2f %.2f -> %.2f %.2f %.2f; drawn %.2f %.2f %.2f; chests %.2f %.2f %.2f / %.2f %.2f %.2f", now.p[0], now.p[1], now.p[2], wanted.p[0],
                        wanted.p[1], wanted.p[2], drawn.p[0], drawn.p[1], drawn.p[2], naviChest.p[0], naviChest.p[1], naviChest.p[2], humanChest.p[0], humanChest.p[1], humanChest.p[2]);
                }
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
            return true;
        }

        // Right after the graph's evaluation into the instance's pose (0x1418CDDC0), before the
        // instance's post-processing (helper bones, IK): the source's pose kept, the target's written,
        // so the target's twist and bend bones are worked out from the rotations it is given.
        std::atomic<bool> gHideTail {false};
        std::atomic<bool> gDrawnCopy {false}; // test: retarget switch drawncopy on|off (the first retarget, Apply)
        std::atomic<bool> gWriteRootTranslations {true}; // test: retarget switch roottrans on|off
        std::atomic<bool> gThighKeepRoll {false};  // retarget switch thighroll on|off
        std::atomic<bool> gThighCompensate {true}; // retarget switch thighcomp on|off
        std::atomic<int> gLiftBone {-1};
        std::atomic<float> gLiftOffset {0.0f};
        void ApplyAfterGraph(uintptr_t instance) {
            if (!instance
                || (instance != gSourceInstance.load(std::memory_order_relaxed) && instance != gTargetInstance.load(std::memory_order_relaxed)
                    && (!gOutfitFollow.load(std::memory_order_relaxed) || instance != gOutfitInstance.load(std::memory_order_relaxed)))) {
                return;
            }
            std::lock_guard lock(gEvalMutex);
            if (gOutfitFollow.load() && gTargetInstance && gOutfitFor != gTargetInstance) {
                FindOutfit(gTargetInstance);
            }
            if (instance && instance == gOutfitInstance && gOutfitFollow.load()) {
                ApplyOutfit(instance);
                return;
            }
            float *rotations = nullptr;
            uint32_t count   = 0;
            if (instance == gSourceInstance) {
                // The graph's output: the marker's rotation and the translations (root motion) are
                // read here; the bones' rotations come from the drawn pose (WorldRetarget).
                CaptureSource(instance);
                // Test (retarget switch hidetail): the Na'vi's tail and braid roots sent 100 m away.
                if (gHideTail.load()) {
                    float *tailTranslations = nullptr;
                    uint32_t tailCount = 0;
                    if (TranslationsOf(instance, &tailTranslations, &tailCount)) {
                        for (const int bone : {16, 164}) {
                            if (static_cast<uint32_t>(bone) < tailCount) {
                                tailTranslations[bone * 4 + 2] -= 100.0f;
                            }
                        }
                    }
                }
                // The Na'vi's weapon bones sent 100 m under the ground: hiding the Na'vi does not hide
                // the weapon it carries, which hung at the human's shoulder or across its legs depending
                // on the heading (its weapon bones turn with the world, 86 degrees from 0 to 170).
                if (gWeaponOnHuman.load() && !gWeaponGrip.load() && !gWeaponFinal.load() && !gWeaponPalette.load() && gFollowSource.load()) {
                    PlaceWeaponMain(instance);
                }
                else if (gHideSourceWeapon.load() && gFollowSource.load()) {
                    float *weaponTranslations = nullptr;
                    uint32_t weaponCount = 0;
                    if (TranslationsOf(instance, &weaponTranslations, &weaponCount)) {
                        for (const int bone : gEvalSourceWeaponBones) {
                            if (bone >= 0 && bone < static_cast<int>(weaponCount)) {
                                const float away[3] = {0.0f, -100.0f, 0.0f};
                                VecToPose(away, weaponTranslations + bone * 4);
                            }
                        }
                    }
                }
                if (const int test = gWeaponBoneTest.load(); test >= 0 && test < static_cast<int>(gEvalSourceWeaponBones.size())) {
                    float *t = nullptr;
                    uint32_t n = 0;
                    const int bone = gEvalSourceWeaponBones[test];
                    if (TranslationsOf(instance, &t, &n) && bone < static_cast<int>(n)) {
                        float v[3];
                        VecFromPose(t + bone * 4, v);
                        v[1] += 0.3f;
                        VecToPose(v, t + bone * 4);
                    }
                }
                if (gEvalSourceMarker >= 0 && static_cast<size_t>(gEvalSourceMarker * 4 + 3) < gSourceRotations.size()) {
                    std::memcpy(gSourceMarkerLocal, gSourceRotations.data() + gEvalSourceMarker * 4, sizeof(gSourceMarkerLocal));
                }
            }
            else if (instance == gTargetInstance && !gSourceRotations.empty() && RotationsOf(instance, &rotations, &count)) {
                // target = rest_target * (rest_source^-1 * source): the source's motion from its rest
                // pose, put on the target's rest pose (the two skeletons do not rest alike).
                float *ownTranslations = nullptr;
                uint32_t ownTranslationCount = 0;
                TranslationsOf(instance, &ownTranslations, &ownTranslationCount);
                // The NPC's weapon bones (and what hangs from them) kept as its own graph posed them, on
                // the retargeted hands and chest, rather than sent 100 m down (gHideNpcWeapon, now off):
                // what hangs from them may stretch towards them (suspected for a dark blade from the hip to
                // the ground, 2026-12-09; not proven). retarget switch keepweapon on|off.
                std::vector<float> keptWeapon;
                if (gKeepNpcWeapon.load() && ownTranslations) {
                    keptWeapon.reserve(gEvalWeaponTree.size() * 8);
                    for (const int bone : gEvalWeaponTree) {
                        if (bone >= 0 && static_cast<uint32_t>(bone) < count && static_cast<uint32_t>(bone) < ownTranslationCount) {
                            keptWeapon.insert(keptWeapon.end(), rotations + bone * 4, rotations + bone * 4 + 4);
                            keptWeapon.insert(keptWeapon.end(), ownTranslations + bone * 4, ownTranslations + bone * 4 + 4);
                        }
                        else {
                            keptWeapon.insert(keptWeapon.end(), 8, 0.0f);
                        }
                    }
                }
                // The graph's own thigh rotations, for their roll (below).
                Quat graphThigh[4] {};
                int thighs[4][2] {};
                int thighCount = 0;
                for (const Limb &limb : gEvalLimbs) {
                    if (limb.foot && thighCount < 4 && limb.upper >= 0 && limb.lower >= 0 && static_cast<uint32_t>(std::max(limb.upper, limb.lower)) < count) {
                        thighs[thighCount][0] = limb.upper;
                        thighs[thighCount][1] = limb.lower;
                        graphThigh[thighCount++] = Normalized(FromPose(rotations + limb.upper * 4));
                    }
                }
                const bool world = gRetargetMode >= 2 && gRetargetMode <= 5 && WorldRetarget(rotations, count, ownTranslations, ownTranslationCount);
                // The NPC's own weapon hangs from its weapon bones, which follow the Na'vi's (placed for the
                // Na'vi's weapon in hand): its rifle hung from the hip to the knee, at an angle that changed
                // with the heading (2026-12-09). Sent 100 m under the ground (retarget switch npcweapon on|off).
                if (gHideNpcWeapon.load() && ownTranslations) {
                    for (const int bone : gEvalWeaponBones) {
                        if (bone >= 0 && static_cast<uint32_t>(bone) < ownTranslationCount) {
                            const float away[3] = {0.0f, -100.0f, 0.0f};
                            VecToPose(away, ownTranslations + bone * 4);
                        }
                    }
                }
                for (const Pair &pair : gEvalPairs) {
                    if (world || (gRetargetMode >= 2 && gRetargetMode <= 5)) {
                        break; // world modes refused this frame: the target keeps its own pose
                    }
                    if (pair.target >= static_cast<int>(count) || pair.source * 4 + 3 >= static_cast<int>(gSourceRotations.size()) || pair.source >= static_cast<int>(gEvalSourceRest.size())
                        || pair.target >= static_cast<int>(gEvalTargetRest.size())) {
                        continue;
                    }
                    const float *sq = gSourceRotations.data() + pair.source * 4; // w, x, y, z
                    float *tq       = rotations + pair.target * 4;
                    if (gRetargetMode == 0) {
                        std::memcpy(tq, sq, sizeof(float) * 4);
                        continue;
                    }
                    const Quat motion = Mul(Conj(gEvalSourceRest[pair.source]), Quat {sq[1], sq[2], sq[3], sq[0]});
                    const Quat result = Mul(gEvalTargetRest[pair.target], motion);
                    tq[0] = result.w;
                    tq[1] = result.x;
                    tq[2] = result.y;
                    tq[3] = result.z;
                }
                for (const ExtraParent &extra : gEvalExtraParents) {
                    if (world) {
                        break; // the world retarget goes through the extra parent by itself
                    }
                    if (extra.bone >= static_cast<int>(count) || extra.parent >= static_cast<int>(count)) {
                        continue;
                    }
                    float *bq       = rotations + extra.bone * 4; // w, x, y, z
                    const float *pq = rotations + extra.parent * 4;
                    const Quat result = Mul(Conj(Quat {pq[1], pq[2], pq[3], pq[0]}), Quat {bq[1], bq[2], bq[3], bq[0]});
                    bq[0] = result.w;
                    bq[1] = result.x;
                    bq[2] = result.y;
                    bq[3] = result.z;
                }
                // Translations: the root and the pelvis carry the source's motion (climbing, jumping,
                // crouching move the body off the agent's place), at the human's size; every other shared
                // bone keeps its rest offset (the human's own bone lengths, not its own animation's,
                // which pulled the bones about while it was moved).
                float *translations = nullptr;
                uint32_t translationCount = 0;
                if (TranslationsOf(instance, &translations, &translationCount)) {
                    float heightRatio = gEvalHeightRatio;
                    const auto legLength = [](const float *t, size_t count, const int *bones) {
                        float length = 0.0f;
                        for (int i = 0; i < 2; ++i) {
                            if (bones[i] < 0 || static_cast<size_t>(bones[i]) >= count) {
                                return 0.0f;
                            }
                            length += Length3(t + bones[i] * 4 + 1);
                        }
                        return length;
                    };
                    const float sourceLeg = legLength(gSourceTranslations.data(), gSourceTranslations.size() / 4, gEvalSourceLeg);
                    const float targetLeg = legLength(translations, translationCount, gEvalTargetLeg);
                    if (sourceLeg > 0.1f && targetLeg > 0.1f) {
                        heightRatio = targetLeg / sourceLeg;
                    }
                    for (const Pair &pair : gEvalPairs) {
                        if (pair.target >= static_cast<int>(translationCount) || !gWriteRootTranslations.load()) {
                            continue;
                        }
                        float *t = translations + pair.target * 4;
                        // Laid out as the rotations: an unused first float, then x, y (up), z (read live).
                        if (world && pair.target == gEvalTargetMarker && pair.source * 4 + 3 < static_cast<int>(gSourceTranslations.size())) {
                            // The marker's offset is root motion (climbing): the source's, unscaled.
                            const float *st = gSourceTranslations.data() + pair.source * 4;
                            t[1] = st[1];
                            t[2] = st[2];
                            t[3] = st[3];
                            continue;
                        }
                        // World mode: the pelvis from the source's feet, its height above them at the
                        // target's size: the feet stay on the source's (climbing lifts the human with
                        // them), crouching still scales (play_as_human.md 11.5).
                        if (world && pair.target == gEvalTargetPelvis && gEvalSourcePelvis >= 0 && gEvalSourceFeet[0] >= 0 && gEvalSourceFeet[1] >= 0
                            && static_cast<size_t>(std::max({gEvalSourcePelvis, gEvalSourceFeet[0], gEvalSourceFeet[1]}) * 3 + 2) < gSourcePositions.size()) {
                            const float *pelvis = gSourcePositions.data() + gEvalSourcePelvis * 3;
                            const float *a = gSourcePositions.data() + gEvalSourceFeet[0] * 3, *b = gSourcePositions.data() + gEvalSourceFeet[1] * 3;
                            const float anchor[3] = {(a[0] + b[0]) * 0.5f, std::min(a[1], b[1]), (a[2] + b[2]) * 0.5f};
                            float v[3];
                            for (int k = 0; k < 3; ++k) {
                                v[k] = anchor[k] + (pelvis[k] - anchor[k]) * heightRatio;
                            }
                            VecToPose(v, t);
                            continue;
                        }
                        if ((pair.target == gEvalTargetPelvis || pair.source == gEvalSourceRoot) && pair.source * 4 + 3 < static_cast<int>(gSourceTranslations.size())) {
                            const float *st = gSourceTranslations.data() + pair.source * 4;
                            t[1] = st[1] * heightRatio;
                            t[2] = st[2] * heightRatio;
                            t[3] = st[3] * heightRatio;
                        }
                        // (The other bones keep their own: the skeleton resource's "rest" rows written
                        // there scrambled the body, 2026-11-27: not local translations as they are.)
                    }
                }
                // A thigh keeps the graph's roll about itself: the Na'vi's roll there (31 degrees on the right
                // thigh, 4 on the left) went to the thigh's twist bones, and the thigh's skin was drawn as a
                // dark blade from the hip to the ground (2026-12-09). The shin takes the roll taken off, so the
                // knee and everything below stay where they were solved. retarget switch thighroll on|off.
                if (gThighKeepRoll.load() && ownTranslations) {
                    for (int k = 0; k < thighCount; ++k) {
                        const int upper = thighs[k][0], lower = thighs[k][1];
                        if (static_cast<uint32_t>(lower) >= ownTranslationCount) {
                            continue;
                        }
                        float axis[3];
                        VecFromPose(ownTranslations + lower * 4, axis);
                        const float length = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
                        if (length < 1e-4f) {
                            continue;
                        }
                        const Quat ours = Normalized(FromPose(rotations + upper * 4));
                        const Quat d    = Normalized(Mul(Conj(graphThigh[k]), ours));
                        const float along = (d.x * axis[0] + d.y * axis[1] + d.z * axis[2]) / length;
                        const Quat twist  = Normalized(Quat {axis[0] / length * along, axis[1] / length * along, axis[2] / length * along, d.w});
                        Quat thigh = Normalized(Mul(ours, Conj(twist)));
                        if (thigh.x * ours.x + thigh.y * ours.y + thigh.z * ours.z + thigh.w * ours.w < 0.0f) {
                            thigh = {-thigh.x, -thigh.y, -thigh.z, -thigh.w};
                        }
                        ToPose(thigh, rotations + upper * 4);
                        if (gThighCompensate.load()) {
                            const Quat shin = Normalized(FromPose(rotations + lower * 4));
                            Quat moved      = Normalized(Mul(twist, shin));
                            if (moved.x * shin.x + moved.y * shin.y + moved.z * shin.z + moved.w * shin.w < 0.0f) {
                                moved = {-moved.x, -moved.y, -moved.z, -moved.w};
                            }
                            ToPose(moved, rotations + lower * 4);
                        }
                    }
                }
                if (!keptWeapon.empty()) {
                    for (size_t k = 0; k < gEvalWeaponTree.size(); ++k) {
                        const int bone = gEvalWeaponTree[k];
                        if (bone >= 0 && static_cast<uint32_t>(bone) < count && static_cast<uint32_t>(bone) < ownTranslationCount) {
                            std::memcpy(rotations + bone * 4, keptWeapon.data() + k * 8, 16);
                            std::memcpy(ownTranslations + bone * 4, keptWeapon.data() + k * 8 + 4, 16);
                        }
                    }
                }
                // Test (retarget lift <bone> <offset>): one bone's local translation pushed along its second lane.
                if (const int lift = gLiftBone.load(); lift >= 0 && static_cast<uint32_t>(lift) < ownTranslationCount) {
                    ownTranslations[lift * 4 + 2] += gLiftOffset.load();
                }
                if (++gEvalApplied == 1 || gEvalApplied % 600 == 0) {
                    Core::Trace("retarget: %u evaluations retargeted (%u target bones)", gEvalApplied, count);
                }
            }
        }

        // The agent's animation instance as the game gets it (0x143794420): its client controller
        // *(agent+0x388), virtual +0x158(controller, &out).
        uintptr_t InstanceOf(uintptr_t agent) {
            __try {
                const uintptr_t controller = *reinterpret_cast<const uintptr_t *>(agent + 0x388);
                if (!controller) {
                    return 0;
                }
                uint64_t out      = 0;
                const auto getter = (*reinterpret_cast<uintptr_t(__fastcall *const *const *)(uintptr_t, uint64_t *)>(controller))[0x158 / 8];
                return getter(controller, &out);
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        // The agent's animation instance: the game's getter; else one of the instances evaluated
        // lately that the agent points at (its own memory only: following its pointers may touch the
        // game's guard pages).
        uintptr_t FindInstance(uintptr_t agent) {
            if (const uintptr_t instance = InstanceOf(agent)) {
                Core::Trace("retarget: agent %p's animation instance %p (its controller's)", reinterpret_cast<void *>(agent), reinterpret_cast<void *>(instance));
                return instance;
            }
            std::vector<uintptr_t> seen;
            for (const auto &slot : gSeen) {
                if (const uintptr_t instance = slot.load(std::memory_order_relaxed)) {
                    seen.push_back(instance);
                }
            }
            const auto isSeen = [&](uintptr_t value) {
                return std::find(seen.begin(), seen.end(), value) != seen.end();
            };
            for (uintptr_t offset = 0; offset < 0x2000; offset += 8) {
                uintptr_t value = 0;
                if (!ReadPointer(agent + offset, &value)) {
                    break;
                }
                if (isSeen(value)) {
                    Core::Trace("retarget: agent %p's animation instance %p at +0x%llx", reinterpret_cast<void *>(agent), reinterpret_cast<void *>(value), static_cast<unsigned long long>(offset));
                    return value;
                }
            }
            // The other way: an instance that points back at the agent or at its char state.
            uintptr_t state = 0;
            ReadPointer(agent + kCharState, &state);
            for (const uintptr_t instance : seen) {
                for (uintptr_t offset = 0; offset < 0x3000; offset += 8) {
                    uintptr_t value = 0;
                    if (!ReadPointer(instance + offset, &value)) {
                        break;
                    }
                    if (value == agent || (state && value == state)) {
                        Core::Trace("retarget: agent %p's animation instance %p: instance+0x%llx holds the %s", reinterpret_cast<void *>(agent), reinterpret_cast<void *>(instance),
                            static_cast<unsigned long long>(offset), value == agent ? "agent" : "char state");
                        return instance;
                    }
                }
            }
            for (const uintptr_t instance : seen) {
                float *rotations = nullptr;
                uint32_t count   = 0;
                uintptr_t graph  = 0;
                ReadPointer(instance + 0x60, &graph);
                if (RotationsOf(instance, &rotations, &count)) {
                    Core::Trace("retarget:   instance %p: %u bones, graph %p", reinterpret_cast<void *>(instance), count, reinterpret_cast<void *>(graph));
                }
            }
            Core::Trace("retarget: no animation instance found for agent %p (%zu seen)", reinterpret_cast<void *>(agent), seen.size());
            return 0;
        }
    } // namespace

    namespace {
        // The weapon's place, each update (0x14413EAE0, docs/re/weapon_attach.md): (attach, its owner's
        // animation instance, the owner's entity matrix). The game puts the weapon entity at the owner's
        // weapon hand transform (instance+0x14C0, model space) times the entity matrix. For the hidden
        // Na'vi's weapon, the human's hand and entity are used instead.
        constexpr uintptr_t kWeaponAttachRva = 0x413EAE0;
        constexpr uint8_t kWeaponAttachStart[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x57, 0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00};
        constexpr uintptr_t kHandTransformToRowsRva = 0x180E500; // (transform*, float[16] out)
        constexpr uintptr_t kSetEntityMatrixRva     = 0x2E021C0; // (entity, const float[16])
        using WeaponAttach_t = void(__fastcall *)(uintptr_t, uintptr_t, const float *);
        WeaponAttach_t WeaponAttach_original = nullptr;

        bool AttachOnHuman(uintptr_t attach, uintptr_t humanAgent, uintptr_t humanInstance) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                if (*reinterpret_cast<const int *>(attach + 8) < 0) {
                    return false;
                }
                const uintptr_t weapon = *reinterpret_cast<const uintptr_t *>(attach);
                if (!weapon) {
                    return false;
                }
                float hand[16] {}, entity[16] {}, world[16] {};
                reinterpret_cast<float *(__fastcall *)(uintptr_t, float *)>(base + kHandTransformToRowsRva)(humanInstance + 0x14C0, hand);
                std::memcpy(entity, reinterpret_cast<const void *>(humanAgent + 0x40), sizeof(entity));
                const float scale = gWeaponOnHumanScale.load();
                for (int k = 0; k < 12; ++k) {
                    if (k % 4 != 3) {
                        hand[k] *= scale; // the weapon's axes: a Na'vi weapon at human size
                    }
                }
                for (int r = 0; r < 4; ++r) {
                    for (int c = 0; c < 4; ++c) {
                        world[r * 4 + c] = hand[r * 4] * entity[c] + hand[r * 4 + 1] * entity[4 + c] + hand[r * 4 + 2] * entity[8 + c] + hand[r * 4 + 3] * entity[12 + c];
                    }
                }
                reinterpret_cast<void(__fastcall *)(uintptr_t, const float *)>(base + kSetEntityMatrixRva)(weapon, world);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void Mul4(const float *a, const float *b, float *out);
        bool InvertAffine(const float *m, float *out);
        bool ReadEntity(uintptr_t agent, float *out) {
            __try {
                std::memcpy(out, reinterpret_cast<const void *>(agent + 0x40), sizeof(float) * 16);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        // Main thread, after the Na'vi's update (gEvalMutex held): the drawn matrices are in the sector frame,
        // the entity matrices in the world; the marker bone is the entity's place in the sector frame.
        void WeaponPlaceFromDrawn(uintptr_t navi, uintptr_t human) {
            const int nh = gEvalSourceWeaponHand, th = gEvalTargetWeaponHand, nm = gEvalSourceMarker, tm = gEvalTargetMarker;
            const size_t nCount = gSourceSnapshot.size() / 16, tCount = gTargetSnapshot.size() / 16;
            float naviEntity[16], humanEntity[16];
            if (!navi || !human || nh < 0 || th < 0 || nm < 0 || tm < 0 || static_cast<size_t>(std::max(nh, nm)) >= nCount || static_cast<size_t>(std::max(th, tm)) >= tCount
                || !ReadEntity(navi, naviEntity) || !ReadEntity(human, humanEntity)) {
                return;
            }
            const float *nHand = gSourceSnapshot.data() + nh * 16, *nMarker = gSourceSnapshot.data() + nm * 16;
            const float *tHand = gTargetSnapshot.data() + th * 16, *tMarker = gTargetSnapshot.data() + tm * 16;
            float sectorEntity[16], inverse[16];
            std::memcpy(sectorEntity, naviEntity, sizeof(sectorEntity));
            sectorEntity[12] = nMarker[12], sectorEntity[13] = nMarker[13], sectorEntity[14] = nMarker[14];
            if (!InvertAffine(sectorEntity, inverse)) {
                return;
            }
            // Both in the drawn (sector) frame: the weapon's skeleton is drawn on the Na'vi's hand there, the
            // entity matrix the game gives it is the identity, and ours is applied on top (measured 2026-12-08).
            WeaponPlace next {};
            std::memcpy(next.naviModel, nHand, sizeof(next.naviModel));
            std::memcpy(next.place, nHand, sizeof(next.place));
            for (int c = 0; c < 3; ++c) {
                next.place[12 + c] = tHand[12 + c] + (humanEntity[12 + c] - tMarker[12 + c]) - (naviEntity[12 + c] - nMarker[12 + c]);
            }
            next.valid = true;
            std::lock_guard lock(gWeaponPlaceMutex);
            gWeaponPlace = next;
        }

        // Diagnostic: who places an entity at the Na'vi's weapon hand (the set-entity-matrix function,
        // 0x142E021C0, hooked while gWeaponProbe is on): its caller and the entity, traced every 5 s.
        using SetEntityMatrix_t = void(__fastcall *)(uintptr_t, const float *);
        SetEntityMatrix_t SetEntityMatrix_original = nullptr;
        std::atomic<bool> gWeaponProbe {false};
        float gProbeHand[3] {};
        std::atomic<bool> gProbeHandSet {false};
        struct ProbeHit {
            uintptr_t caller, entity;
            uint32_t count;
        };
        ProbeHit gProbeHits[8] {};
        std::mutex gProbeMutex;

        // Set during the Na'vi weapon's update when it is held by the human (WeaponUpdateHook): the weapon's
        // matrix, set at its end, is moved from the Na'vi's weapon hand onto the human's.
        thread_local bool tWeaponOnHuman = false;
        thread_local bool tHideHumanWeapon = false;
        std::atomic<bool> gHideHumanWeapon {false};
        thread_local bool tWeaponMeasure = false; // the Na'vi shown: its weapon's matrix measured against its hand
        // Test (console: wf <traced address> ...): this matrix given to the shown Na'vi's weapon instead, when
        // its last float (the 17th) is 1.
        float gWeaponTest[17] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        bool CorrectWeaponMatrix(const float *m, float *out);
        void MeasureWeaponMatrix(const float *m);

        // Test (retarget switch wupdlift): the Na'vi's C_weaponAttachmentWorld final row lifted 1 m only while its
        // weapon updates, then put back.
        std::atomic<bool> gWeaponUpdateLift {false};
        bool SwapRootRow(uintptr_t instance, int bone, float *saved, bool lift) {
            __try {
                float *rows = *reinterpret_cast<float *const *>(instance + 0x2840);
                const uint32_t n = *reinterpret_cast<const uint32_t *>(instance + 0x2848);
                if (!rows || bone < 0 || static_cast<uint32_t>(bone) >= n) {
                    return false;
                }
                float *row = rows + bone * 20;
                if (lift) {
                    std::memcpy(saved, row, 16 * sizeof(float));
                    row[13] += 1.0f;
                    row[14] += 1.0f;
                }
                else {
                    std::memcpy(row, saved, 16 * sizeof(float));
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        std::atomic<int> gPalInputLift {-1}; // retarget switch wpalin<bone>: that Na'vi bone lifted in the palette input
        // The held weapon moved onto the human at render time (retarget switch weaponpal): the skinning palette
        // builder 0x142C2CB80 (palette object, ?, animation instance, root world float[16]) chains an instance's
        // final pose onto its root world; the weapon's 3-bone instance gets the Na'vi's weapon attachment as its
        // root. That root is taken from the Na'vi's R_handWeapon onto the human's, at the human's size, for the
        // palette only: the camera and the aim keep reading the Na'vi's pose. Row vectors (p' = p x M).
        constexpr uintptr_t kPaletteBuildRva = 0x2C2CB80;
        constexpr uint8_t kPaletteBuildStart[] = {0x48, 0x89, 0x54, 0x24, 0x10, 0x53, 0x55, 0x57, 0x41, 0x54};
        using PaletteBuild_t = bool(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, float *);
        PaletteBuild_t PaletteBuild_original = nullptr;
        std::atomic<uintptr_t> gWeaponPalInstance {0};
        std::mutex gPalMutex;
        struct PalState {
            float naviRoot[16], naviHand[16];
            float humanHand[16], naviRootAtHuman[16];
            float naviChest[16], humanChest[16];
            bool chests = false;
            bool navi = false, human = false;
            uint32_t moved = 0;
        } gPal;

        void MatMul(const float *a, const float *b, float *out) {
            float r[16];
            for (int i = 0; i < 4; ++i) {
                for (int j = 0; j < 4; ++j) {
                    r[i * 4 + j] = a[i * 4] * b[j] + a[i * 4 + 1] * b[4 + j] + a[i * 4 + 2] * b[8 + j] + a[i * 4 + 3] * b[12 + j];
                }
            }
            std::memcpy(out, r, sizeof(r));
        }
        // Inverse of an affine row-vector matrix (3x3 block and translation row, last column 0 0 0 1).
        bool MatInverseAffine(const float *m, float *out) {
            const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
            const float A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
            const float det = a * A + b * B + c * C;
            if (std::fabs(det) < 1e-12f || !std::isfinite(det)) {
                return false;
            }
            const float k = 1.0f / det;
            float r[16] {};
            r[0] = A * k, r[1] = -(b * i - c * h) * k, r[2] = (b * f - c * e) * k;
            r[4] = B * k, r[5] = (a * i - c * g) * k, r[6] = -(a * f - c * d) * k;
            r[8] = C * k, r[9] = -(a * h - b * g) * k, r[10] = (a * e - b * d) * k;
            const float tx = m[12], ty = m[13], tz = m[14];
            r[12] = -(tx * r[0] + ty * r[4] + tz * r[8]);
            r[13] = -(tx * r[1] + ty * r[5] + tz * r[9]);
            r[14] = -(tx * r[2] + ty * r[6] + tz * r[10]);
            r[15] = 1.0f;
            std::memcpy(out, r, sizeof(r));
            return true;
        }
        bool ReadPaletteBone(uintptr_t palette, uintptr_t instance, int bone, float *out) {
            __try {
                const uintptr_t mats = *reinterpret_cast<const uintptr_t *>(palette + 0x20);
                const uint32_t n = *reinterpret_cast<const uint32_t *>(instance + 0x2848);
                if (!mats || bone < 0 || static_cast<uint32_t>(bone) >= n) {
                    return false;
                }
                std::memcpy(out, reinterpret_cast<const void *>(mats + static_cast<uintptr_t>(bone) * 0x40), 16 * sizeof(float));
                return std::isfinite(out[12]) && std::isfinite(out[13]) && std::isfinite(out[14]);
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        // The Na'vi's palette entries under C_weaponAttachmentWorld (its held weapon is skinned to them), moved
        // from its R_handWeapon onto the human's (this frame's Na'vi hand; the human's from its last build,
        // carried by the Na'vi's root since).
        std::vector<int> gPalWeaponBones;
        std::atomic<int> gPalBoneTest {-1}; // retarget switch wpal<k>: weapon bone k lifted 1 m in the palette
        int gPalWeaponFor = -1;
        bool WritePaletteBones(uintptr_t palette, uint32_t count, const std::vector<int> &bones, const float *d) {
            __try {
                float *mats = *reinterpret_cast<float *const *>(palette + 0x20);
                if (!mats) {
                    return false;
                }
                for (const int b : bones) {
                    if (static_cast<uint32_t>(b) < count) {
                        MatMul(mats + b * 16, d, mats + b * 16);
                    }
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        uint32_t SafeBoneCount(uintptr_t instance);
        void MoveNaviWeaponBones(uintptr_t palette, uintptr_t instance, const float *root) {
            const int wb = gWeaponMainSource, sh = gEvalSourceWeaponHand;
            if (wb < 0 || sh < 0) {
                return;
            }
            if (gPalWeaponFor != wb) {
                gPalWeaponBones.clear();
                const auto &parents = gEvalSourceParents;
                for (int b = 0; b < static_cast<int>(parents.size()); ++b) {
                    for (int a = b, guard = 0; a >= 0 && guard < 256; a = parents[a], ++guard) {
                        if (a == wb) {
                            gPalWeaponBones.push_back(b);
                            break;
                        }
                    }
                }
                gPalWeaponFor = wb;
                Core::Trace("retarget: palette: %zu bones under C_weaponAttachmentWorld (hand %d inside: %d)", gPalWeaponBones.size(), sh,
                    std::find(gPalWeaponBones.begin(), gPalWeaponBones.end(), sh) != gPalWeaponBones.end() ? 1 : 0);
            }
            float naviHand[16];
            if (gPalWeaponBones.empty() || !ReadPaletteBone(palette, instance, sh, naviHand)) {
                return;
            }
            float d[16];
            {
                std::lock_guard lock(gPalMutex);
                if (!gPal.human) {
                    return;
                }
                float invThen[16], invHand[16], hh[16];
                if (!MatInverseAffine(gPal.naviRootAtHuman, invThen) || !MatInverseAffine(naviHand, invHand)) {
                    return;
                }
                MatMul(gPal.humanHand, invThen, hh);
                MatMul(hh, root, hh);
                const float s = gWeaponOnHumanScale.load();
                const float scale[16] = {s, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, 0, 0, 0, 1};
                MatMul(invHand, scale, d);
                MatMul(d, hh, d);
                for (const float v : d) {
                    if (!std::isfinite(v)) {
                        return;
                    }
                }
                ++gPal.moved;
            }
            WritePaletteBones(palette, SafeBoneCount(instance), gPalWeaponBones, d);
        }

        void RecordPaletteHand(uintptr_t palette, uintptr_t instance, const float *root, bool isNavi) {
            const int bone = isNavi ? gEvalSourceWeaponHand : gEvalTargetWeaponHand;
            float hand[16], chest[16];
            if (!ReadPaletteBone(palette, instance, bone, hand)) {
                return;
            }
            const bool haveChest = ReadPaletteBone(palette, instance, isNavi ? gWeaponChestSource : gWeaponChestTarget, chest);
            std::lock_guard lock(gPalMutex);
            if (haveChest) {
                std::memcpy(isNavi ? gPal.naviChest : gPal.humanChest, chest, sizeof(chest));
                gPal.chests = gPal.chests || !isNavi;
            }
            if (isNavi) {
                std::memcpy(gPal.naviRoot, root, sizeof(gPal.naviRoot));
                std::memcpy(gPal.naviHand, hand, sizeof(hand));
                gPal.navi = true;
            }
            else if (gPal.navi) {
                std::memcpy(gPal.humanHand, hand, sizeof(hand));
                std::memcpy(gPal.naviRootAtHuman, gPal.naviRoot, sizeof(gPal.naviRoot));
                gPal.human = true;
            }
        }
        bool MoveRootRow(uintptr_t instance, int bone, float *saved, const float *d) {
            __try {
                float *rows = *reinterpret_cast<float *const *>(instance + 0x2840);
                const uint32_t n = *reinterpret_cast<const uint32_t *>(instance + 0x2848);
                if (!rows || bone < 0 || static_cast<uint32_t>(bone) >= n) {
                    return false;
                }
                float *row = rows + bone * 20;
                std::memcpy(saved, row, 16 * sizeof(float));
                MatMul(saved, d, row);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        uint32_t SafeBoneCount(uintptr_t instance) {
            __try {
                return *reinterpret_cast<const uint32_t *>(instance + 0x2848);
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }
        bool __fastcall PaletteBuildHook(uintptr_t palette, uintptr_t a2, uintptr_t instance, float *root) {
            if (!instance || !root || !gWeaponOnHuman.load(std::memory_order_relaxed) || !gFollowSource.load(std::memory_order_relaxed)) {
                return PaletteBuild_original(palette, a2, instance, root);
            }
            const uintptr_t navi = gSourceInstance, human = gTargetInstance; // read without the lock: stable while followed
            if (instance == gWeaponPalInstance.load(std::memory_order_relaxed) && gWeaponPalette.load(std::memory_order_relaxed)) {
                float moved[16];
                bool ok = false;
                {
                    std::lock_guard lock(gPalMutex);
                    if (gPal.navi && gPal.human) {
                        // The human's hand now: last build's, carried by the Na'vi's root since then.
                        float invThen[16], invHand[16], hh[16], d[16];
                        if (MatInverseAffine(gPal.naviRootAtHuman, invThen) && MatInverseAffine(gPal.naviHand, invHand)) {
                            MatMul(gPal.humanHand, invThen, hh);
                            MatMul(hh, gPal.naviRoot, hh);
                            const float s = gWeaponOnHumanScale.load();
                            const float scale[16] = {s, 0, 0, 0, 0, s, 0, 0, 0, 0, s, 0, 0, 0, 0, 1};
                            MatMul(invHand, scale, d);
                            MatMul(d, hh, d);
                            MatMul(root, d, moved);
                            ok = std::isfinite(moved[12]) && std::isfinite(moved[13]) && std::isfinite(moved[14]);
                            ++gPal.moved;
                        }
                    }
                }
                if (ok) {
                    float saved[16];
                    std::memcpy(saved, root, sizeof(saved));
                    std::memcpy(root, moved, sizeof(moved));
                    const bool r = PaletteBuild_original(palette, a2, instance, root);
                    std::memcpy(root, saved, sizeof(saved));
                    return r;
                }
                return PaletteBuild_original(palette, a2, instance, root);
            }
            if (instance == navi && gWeaponPalette.load(std::memory_order_relaxed) && gPalInputLift.load(std::memory_order_relaxed) < 0) {
                // The weapon root's final row (Na'vi model space) re-expressed from the Na'vi's hand to the human's,
                // in the palette's input only, put back right after: the camera and aim never see it.
                float d[16] {};
                bool haveD = false;
                {
                    std::lock_guard lock(gPalMutex);
                    float invRoot[16], invHuman[16], nhm[16], hhm[16], invNhm[16];
                    if (gPal.navi && gPal.human && MatInverseAffine(gPal.naviRoot, invRoot) && MatInverseAffine(gPal.naviRootAtHuman, invHuman)) {
                        MatMul(gPal.naviHand, invRoot, nhm);
                        MatMul(gPal.humanHand, invHuman, hhm);
                        if (MatInverseAffine(nhm, invNhm)) {
                            const float sc = gWeaponOnHumanScale.load();
                            const float scale[16] = {sc, 0, 0, 0, 0, sc, 0, 0, 0, 0, sc, 0, 0, 0, 0, 1};
                            MatMul(invNhm, scale, d);
                            MatMul(d, hhm, d);
                            haveD = true;
                            for (const float v : d) {
                                haveD = haveD && std::isfinite(v);
                            }
                        }
                    }
                }
                // The back's weapon bones (children of C_spine_04): local' = local x S x humanChest x inv(naviChest),
                // both chests in the Na'vi's model space.
                float e[16] {};
                bool haveE = false;
                {
                    std::lock_guard lock(gPalMutex);
                    float invRoot[16], invHuman[16], ncm[16], hcm[16], invNcm[16];
                    if (gPal.navi && gPal.human && gPal.chests && MatInverseAffine(gPal.naviRoot, invRoot) && MatInverseAffine(gPal.naviRootAtHuman, invHuman)) {
                        MatMul(gPal.naviChest, invRoot, ncm);
                        MatMul(gPal.humanChest, invHuman, hcm);
                        if (MatInverseAffine(ncm, invNcm)) {
                            const float sc = gWeaponOnHumanScale.load();
                            const float scale[16] = {sc, 0, 0, 0, 0, sc, 0, 0, 0, 0, sc, 0, 0, 0, 0, 1};
                            MatMul(scale, hcm, e);
                            MatMul(e, invNcm, e);
                            haveE = true;
                            for (const float v : e) {
                                haveE = haveE && std::isfinite(v);
                            }
                        }
                    }
                }
                float savedBack[2][16];
                bool movedBack[2] {};
                for (int i = 0; i < 2 && haveE; ++i) {
                    movedBack[i] = MoveRootRow(instance, gWeaponBackSource[i], savedBack[i], e);
                }
                float savedRow[16];
                const bool moved = haveD && MoveRootRow(instance, gWeaponMainSource, savedRow, d);
                const bool r = PaletteBuild_original(palette, a2, instance, root);
                for (int i = 0; i < 2; ++i) {
                    if (movedBack[i]) {
                        SwapRootRow(instance, gWeaponBackSource[i], savedBack[i], false);
                    }
                }
                if (moved) {
                    SwapRootRow(instance, gWeaponMainSource, savedRow, false);
                    std::lock_guard lock(gPalMutex);
                    ++gPal.moved;
                }
                RecordPaletteHand(palette, instance, root, true);
                static bool listed = false;
                if (!listed) {
                    listed = true;
                    for (const int b : gEvalSourceWeaponBones) {
                        const int parent = b < static_cast<int>(gEvalSourceParents.size()) ? gEvalSourceParents[b] : -2;
                        const int grand = parent >= 0 && parent < static_cast<int>(gEvalSourceParents.size()) ? gEvalSourceParents[parent] : -2;
                        Core::Trace("retarget: palette: weapon bone %d parent %d grandparent %d", b, parent, grand);
                    }
                    Core::Trace("retarget: palette: C_weaponAttachmentWorld %d, R_handWeapon %d, chest %d", gWeaponMainSource, gEvalSourceWeaponHand, gWeaponChestSource);
                }
                static ULONGLONG at = 0;
                if (GetTickCount64() - at > 3000) {
                    at = GetTickCount64();
                    std::lock_guard lock(gPalMutex);
                    Core::Trace("retarget: palette weapon: d %d moved %d (%u), d row3 %.2f %.2f %.2f, Na'vi hand %.2f %.2f %.2f, human hand %.2f %.2f %.2f", haveD ? 1 : 0, moved ? 1 : 0, gPal.moved,
                        d[12], d[13], d[14], gPal.naviHand[12], gPal.naviHand[13], gPal.naviHand[14], gPal.humanHand[12], gPal.humanHand[13], gPal.humanHand[14]);
                }
                return r;
            }
            if (const int liftBone = gPalInputLift.load(std::memory_order_relaxed); instance == navi && liftBone >= 0) {
                float savedRow[16];
                const bool lifted = SwapRootRow(instance, liftBone, savedRow, true);
                const bool r = PaletteBuild_original(palette, a2, instance, root);
                if (lifted) {
                    SwapRootRow(instance, liftBone, savedRow, false);
                }
                return r;
            }
            const bool result = PaletteBuild_original(palette, a2, instance, root);
            if (instance == gWeaponPalInstance.load(std::memory_order_relaxed)) {
                static ULONGLONG at = 0;
                float b0[16] {};
                if (GetTickCount64() - at > 3000 && ReadPaletteBone(palette, instance, 0, b0)) {
                    at = GetTickCount64();
                    Core::Trace("retarget: palette: weapon %p root arg %.2f %.2f %.2f, bone 0 %.2f %.2f %.2f (thread %lu)", reinterpret_cast<void *>(instance), root[12], root[13], root[14], b0[12], b0[13],
                        b0[14], GetCurrentThreadId());
                }
            }
            if (const int k = gPalBoneTest.load(); instance == navi && k >= 0 && k < static_cast<int>(gEvalSourceWeaponBones.size())) {
                const std::vector<int> one {gEvalSourceWeaponBones[k]};
                const float up[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 1.0f, 0, 1};
                WritePaletteBones(palette, SafeBoneCount(instance), one, up);
            }
            if (instance == navi || instance == human) {
                RecordPaletteHand(palette, instance, root, instance == navi);
                static ULONGLONG at = 0;
                if (instance == navi && GetTickCount64() - at > 3000) {
                    at = GetTickCount64();
                    std::lock_guard lock(gPalMutex);
                    Core::Trace("retarget: palette: Na'vi root %.2f %.2f %.2f hand %.2f %.2f %.2f, human hand %.2f %.2f %.2f, weapon instance %p, moved %u", gPal.naviRoot[12], gPal.naviRoot[13],
                        gPal.naviRoot[14], gPal.naviHand[12], gPal.naviHand[13], gPal.naviHand[14], gPal.humanHand[12], gPal.humanHand[13], gPal.humanHand[14],
                        reinterpret_cast<void *>(gWeaponPalInstance.load()), gPal.moved);
                }
            }
            return result;
        }

        thread_local bool tNaviWeaponUpdate = false;
        void ProbeWeaponEntity(uintptr_t entity) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                const uintptr_t inst = reinterpret_cast<uintptr_t(__fastcall *)(uintptr_t, uintptr_t)>(base + kSkeletonOfRva)(entity, 0);
                if (!inst) {
                    Core::Trace("retarget: weapon entity %p: no instance", reinterpret_cast<void *>(entity));
                    return;
                }
                gWeaponPalInstance = inst;
                const float *rows = *reinterpret_cast<const float *const *>(inst + 0x2840);
                const uint32_t fc = *reinterpret_cast<const uint32_t *>(inst + 0x2848);
                const float *lt = *reinterpret_cast<const float *const *>(inst + 0x1410);
                const uint32_t lc = *reinterpret_cast<const uint32_t *>(inst + 0x1418);
                float v[3] {};
                if (lt && lc) {
                    VecFromPose(lt, v);
                }
                Core::Trace("retarget: weapon entity %p: instance %p, final %u bones root %.2f %.2f %.2f, local %u root %.2f %.2f %.2f, 2A28 %d", reinterpret_cast<void *>(entity),
                    reinterpret_cast<void *>(inst), fc, rows && fc ? rows[12] : 0.0f, rows && fc ? rows[13] : 0.0f, rows && fc ? rows[14] : 0.0f, lc, v[0], v[1], v[2],
                    *reinterpret_cast<const int *>(inst + 0x2A28));
            }
            __except (AVATARMP_EXCEPT) {
                Core::Trace("retarget: weapon entity %p: read failed", reinterpret_cast<void *>(entity));
            }
        }

        void __fastcall SetEntityMatrixHook(uintptr_t entity, const float *m) {
            if (tNaviWeaponUpdate && reinterpret_cast<uintptr_t>(_ReturnAddress()) == reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + 0x401DB3F) {
                static ULONGLONG at = 0;
                if (GetTickCount64() - at > 3000) {
                    at = GetTickCount64();
                    ProbeWeaponEntity(entity);
                }
            }
            if (tHideHumanWeapon) {
                float down[16];
                std::memcpy(down, m, sizeof(down));
                down[13] -= 100.0f;
                SetEntityMatrix_original(entity, down);
                return;
            }
            if (tWeaponMeasure && reinterpret_cast<uintptr_t>(_ReturnAddress()) == reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + 0x401DB3F) {
                MeasureWeaponMatrix(m);
                if (gWeaponTest[16] == 1.0f) {
                    SetEntityMatrix_original(entity, gWeaponTest);
                    return;
                }
            }
            if (tWeaponOnHuman && reinterpret_cast<uintptr_t>(_ReturnAddress()) == reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + 0x401DB3F) {
                float moved[16];
                if (CorrectWeaponMatrix(m, moved)) {
                    SetEntityMatrix_original(entity, moved);
                    return;
                }
            }
            if (gWeaponProbe.load(std::memory_order_relaxed) && gProbeHandSet.load(std::memory_order_relaxed)) {
                const float dx = m[12] - gProbeHand[0], dy = m[13] - gProbeHand[1], dz = m[14] - gProbeHand[2];
                if (dx * dx + dy * dy + dz * dz < 0.36f) {
                    const uintptr_t caller = reinterpret_cast<uintptr_t>(_ReturnAddress());
                    std::lock_guard lock(gProbeMutex);
                    for (auto &h : gProbeHits) {
                        if (h.caller == caller && h.entity == entity) {
                            ++h.count;
                            break;
                        }
                        if (!h.caller) {
                            h = {caller, entity, 1};
                            break;
                        }
                    }
                }
            }
            SetEntityMatrix_original(entity, m);
        }

        // Main thread, after the Na'vi's update: its weapon hand in the world, and the probe's report.
        void ProbeReadHand(uintptr_t agent, uintptr_t instance) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                float hand[16] {}, entity[16] {};
                reinterpret_cast<float *(__fastcall *)(uintptr_t, float *)>(base + 0x180E500)(instance + 0x14C0, hand);
                std::memcpy(entity, reinterpret_cast<const void *>(agent + 0x40), sizeof(entity));
                for (int c = 0; c < 3; ++c) {
                    gProbeHand[c] = hand[12] * entity[c] + hand[13] * entity[4 + c] + hand[14] * entity[8 + c] + entity[12 + c];
                }
                gProbeHandSet = true;
            }
            __except (AVATARMP_EXCEPT) {
            }
        }
        void ProbeWeaponHand(uintptr_t agent, uintptr_t instance) {
            if (!gWeaponProbe.load() || !agent || !instance) {
                return;
            }
            ProbeReadHand(agent, instance);
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            static ULONGLONG at = 0;
            const ULONGLONG now = GetTickCount64();
            if (now - at > 5000) {
                at = now;
                std::lock_guard lock(gProbeMutex);
                Core::Trace("retarget: probe: hand %.2f %.2f %.2f", gProbeHand[0], gProbeHand[1], gProbeHand[2]);
                for (auto &h : gProbeHits) {
                    if (h.caller) {
                        Core::Trace("retarget: probe: entity %p placed there by %llX, %u times", reinterpret_cast<void *>(h.entity),
                            static_cast<unsigned long long>(h.caller - base + 0x140000000ull), h.count);
                    }
                    h = {};
                }
            }
        }

        // The weapon's update (0x14401D400) asks its owner's animation instance here (0x143F966A0, its only
        // caller) and places the weapon from that instance's weapon hand (+0x14C0) and world matrix. For the
        // hidden Na'vi's weapon, the human's instance is given: the weapon follows the human's hand.
        constexpr uintptr_t kWeaponOwnerInstanceRva    = 0x3F966A0;
        constexpr uint8_t kWeaponOwnerInstanceStart[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x48, 0x8B, 0x09};
        using WeaponOwnerInstance_t = uintptr_t(__fastcall *)(uintptr_t);
        WeaponOwnerInstance_t WeaponOwnerInstance_original = nullptr;

        uintptr_t __fastcall WeaponOwnerInstanceHook(uintptr_t weapon) {
            const uintptr_t instance = WeaponOwnerInstance_original(weapon);
            if (gWeaponProbe.load(std::memory_order_relaxed)) {
                static ULONGLONG at = 0;
                static uint32_t calls = 0;
                ++calls;
                const ULONGLONG now = GetTickCount64();
                if (now - at > 5000) {
                    at = now;
                    Core::Trace("retarget: weapon owner instance: %u calls, last weapon %p gives %p (Na'vi %p, human %p)", calls, reinterpret_cast<void *>(weapon), reinterpret_cast<void *>(instance),
                        reinterpret_cast<void *>(gSourceInstance.load()), reinterpret_cast<void *>(gTargetInstance.load()));
                    calls = 0;
                }
            }
            if (instance && gWeaponOnHuman.load() && !gWeaponPalette.load() && instance == gSourceInstance && gTargetInstance && gFollowSource.load() && gFollowTarget.load()) {
                static uint32_t logged = 0;
                if (logged++ % 3600 == 0) {
                    Core::Trace("retarget: the Na'vi's weapon %p placed on the human's hand", reinterpret_cast<void *>(weapon));
                }
                return gTargetInstance;
            }
            return instance;
        }

        void Mul4(const float *a, const float *b, float *out) { // row vectors: out = a * b
            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 4; ++c) {
                    out[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c] + a[r * 4 + 3] * b[12 + c];
                }
            }
        }
        bool InvertAffine(const float *m, float *out) { // rows 0..2 the axes, row 3 the position
            const float a = m[0], b = m[1], c = m[2], d = m[4], e = m[5], f = m[6], g = m[8], h = m[9], i = m[10];
            const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
            if (std::fabs(det) < 1e-8f) {
                return false;
            }
            const float k = 1.0f / det;
            const float r[9] = {(e * i - f * h) * k, (c * h - b * i) * k, (b * f - c * e) * k, (f * g - d * i) * k, (a * i - c * g) * k, (c * d - a * f) * k, (d * h - e * g) * k,
                (b * g - a * h) * k, (a * e - b * d) * k};
            out[0] = r[0], out[1] = r[1], out[2] = r[2], out[3] = 0;
            out[4] = r[3], out[5] = r[4], out[6] = r[5], out[7] = 0;
            out[8] = r[6], out[9] = r[7], out[10] = r[8], out[11] = 0;
            const float *t = m + 12;
            out[12] = -(t[0] * r[0] + t[1] * r[3] + t[2] * r[6]);
            out[13] = -(t[0] * r[1] + t[1] * r[4] + t[2] * r[7]);
            out[14] = -(t[0] * r[2] + t[1] * r[5] + t[2] * r[8]);
            out[15] = 1;
            return true;
        }

        // {name id, bone} pairs of an instance's skeleton (*(instance+0x60)+0xD8, count u16 at +0xE0;
        // the bone in the low 16 bits).
        bool NameMap(uintptr_t instance, std::vector<std::pair<uint32_t, int>> &out) {
            out.clear();
            __try {
                const uintptr_t rig = *reinterpret_cast<const uintptr_t *>(instance + 0x60);
                const uint32_t *entries = *reinterpret_cast<const uint32_t *const *>(rig + 0xD8);
                const uint32_t count = *reinterpret_cast<const uint16_t *>(rig + 0xE0);
                if (!entries || !count || count > 4096) {
                    return false;
                }
                for (uint32_t k = 0; k < count; ++k) {
                    out.emplace_back(entries[k * 2], static_cast<int>(static_cast<int16_t>(entries[k * 2 + 1] & 0xFFFF)));
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        uintptr_t FirstChild(uintptr_t human) {
            __try {
                const uintptr_t entries = *reinterpret_cast<const uintptr_t *>(human + 0x2D0);
                const uint32_t count = *reinterpret_cast<const uint32_t *>(human + 0x2D8);
                return entries && count ? *reinterpret_cast<const uintptr_t *>(entries + 8) : 0;
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }
        void FindOutfit(uintptr_t human) {
            gOutfitFor = human;
            gOutfitInstance = 0;
            gOutfitPairs.clear();
            const uintptr_t child = FirstChild(human);
            std::vector<std::pair<uint32_t, int>> hm, cm;
            std::vector<int> parents;
            if (!child || !NameMap(human, hm) || !NameMap(child, cm) || !ReadParents(child, parents)) {
                Core::Trace("retarget: outfit of %p: none", reinterpret_cast<void *>(human));
                return;
            }
            std::vector<int> humanOf(parents.size(), -1);
            for (const auto &c : cm) {
                for (const auto &h : hm) {
                    if (h.first == c.first && c.second >= 0 && static_cast<size_t>(c.second) < humanOf.size()) {
                        humanOf[c.second] = h.second;
                    }
                }
            }
            for (const int b : TopologicalOrder(parents)) {
                if (humanOf[b] >= 0) {
                    gOutfitPairs.emplace_back(b, humanOf[b]);
                }
            }
            gOutfitParents = parents;
            gOutfitInstance = child;
            Core::Trace("retarget: outfit %p of %p: %zu bones, %zu shared with the body", reinterpret_cast<void *>(child), reinterpret_cast<void *>(human), parents.size(), gOutfitPairs.size());
        }
        void ApplyOutfit(uintptr_t instance) {
            float *rotations = nullptr, *translations = nullptr;
            uint32_t rc = 0, tc = 0;
            const size_t humanBones = gTargetModel.size() / 16;
            if (gOutfitPairs.empty() || !humanBones || !RotationsOf(instance, &rotations, &rc) || !TranslationsOf(instance, &translations, &tc)) {
                return;
            }
            std::vector<int> humanOfOutfit(gOutfitParents.size(), -1);
            for (const auto &pair : gOutfitPairs) {
                humanOfOutfit[pair.first] = pair.second;
            }
            {
                for (const auto &pair : gOutfitPairs) {
                    const int c = pair.first, h = pair.second;
                    if (static_cast<size_t>(h) >= humanBones || static_cast<uint32_t>(c) >= rc || static_cast<uint32_t>(c) >= tc) {
                        continue;
                    }
                    float local[16];
                    const int p = gOutfitParents[c];
                    const int hp = p >= 0 ? humanOfOutfit[p] : -1;
                    if (p < 0) {
                        std::memcpy(local, gTargetModel.data() + h * 16, sizeof(local));
                    }
                    else if (hp >= 0 && static_cast<size_t>(hp) < humanBones) {
                        float inverse[16];
                        if (!InvertAffine(gTargetModel.data() + hp * 16, inverse)) {
                            continue;
                        }
                        Mul4(gTargetModel.data() + h * 16, inverse, local);
                    }
                    else {
                        continue; // under an outfit-only bone: left
                    }
                    Quat q = Normalized(FromRestRows(local));
                    const Quat before = FromPose(rotations + c * 4);
                    if (before.x * q.x + before.y * q.y + before.z * q.z + before.w * q.w < 0.0f) {
                        q = {-q.x, -q.y, -q.z, -q.w};
                    }
                    ToPose(q, rotations + c * 4);
                    VecToPose(local + 12, translations + c * 4);
                }
            }
        }
        // An agent's weapon hand in the world: its animation instance's hand transform (+0x14C0, model
        // space) times its entity matrix (agent+0x40).
        bool WeaponHandWorld(uintptr_t agent, uintptr_t instance, float *out) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                float hand[16] {}, entity[16] {};
                reinterpret_cast<float *(__fastcall *)(uintptr_t, float *)>(base + 0x180E500)(instance + 0x14C0, hand);
                std::memcpy(entity, reinterpret_cast<const void *>(agent + 0x40), sizeof(entity));
                Mul4(hand, entity, out);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
        // m (the weapon's world, placed on the Na'vi's hand) moved to the human's hand, at human size:
        // m * inverse(Na'vi hand) * scale * human hand.
        // The weapon hand in the weapon entity's frame, measured while the Na'vi is shown: hand = K * entity.
        float gWeaponK[16] {};
        bool gWeaponKValid = false;
        void MeasureWeaponMatrix(const float *m) {
            WeaponPlace now {};
            {
                std::lock_guard lock(gWeaponPlaceMutex);
                now = gWeaponPlace;
            }
            float naviEntity[16], hand[16], inverse[16], k[16];
            const uintptr_t navi = gFollowSource.load();
            if (!now.valid || !navi || !ReadEntity(navi, naviEntity) || !InvertAffine(m, inverse)) {
                return;
            }
            Mul4(now.naviModel, naviEntity, hand);
            Mul4(hand, inverse, k);
            std::memcpy(gWeaponK, k, sizeof(k));
            gWeaponKValid = true;
            static ULONGLONG at = 0;
            const ULONGLONG t = GetTickCount64();
            if (t - at > 1000) {
                at = t;
                Core::Trace("retarget: weapon measure: given %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f | %.3f %.3f %.3f %.3f", m[0], m[1], m[2], m[3], m[4], m[5], m[6], m[7], m[8], m[9],
                    m[10], m[11], m[12], m[13], m[14], m[15]);
                Core::Trace("retarget: weapon measure: entity %.2f %.2f %.2f; hand in entity rows %.2f %.2f %.2f | %.2f %.2f %.2f | %.2f %.2f %.2f | pos %.2f %.2f %.2f", m[12], m[13], m[14], k[0], k[1], k[2], k[4], k[5],
                    k[6], k[8], k[9], k[10], k[12], k[13], k[14]);
            }
        }

        bool CorrectWeaponMatrix(const float *m, float *out) {
            WeaponPlace now {};
            {
                std::lock_guard lock(gWeaponPlaceMutex);
                now = gWeaponPlace;
            }
            float inverse[16], scaled[16];
            if (!now.valid || !InvertAffine(now.naviModel, inverse)) {
                return false;
            }
            // The weapon's skeleton carries the Na'vi's weapon hand in its model (its grip drawn at
            // hand-in-model times the entity matrix): entity = inverse(hand in model) * scale * place.
            std::memcpy(scaled, now.place, sizeof(scaled));
            const float scale = gWeaponOnHumanScale.load();
            for (int k = 0; k < 12; ++k) {
                if (k % 4 != 3) {
                    scaled[k] *= scale;
                }
            }
            Mul4(inverse, scaled, out);
            {
                static ULONGLONG at = 0;
                const ULONGLONG t = GetTickCount64();
                if (t - at > 3000) {
                    at = t;
                    Core::Trace("retarget: weapon on human: given %.2f %.2f %.2f, hand in model %.2f %.2f %.2f, place %.2f %.2f %.2f, entity %.2f %.2f %.2f", m[12], m[13], m[14], now.naviModel[12],
                        now.naviModel[13], now.naviModel[14], now.place[12], now.place[13], now.place[14], out[12], out[13], out[14]);
                }
            }
            return true;
        }

        // The held weapon's update (0x14401D400: weapon, ..., ...): *weapon is its owner agent, read for the
        // owner's render visibility (hidden owner: hidden weapon) and the hand to place it on. For the hidden
        // Na'vi's weapon, the human is its owner for the call.
        constexpr uintptr_t kWeaponUpdateRva    = 0x401D400;
        constexpr uint8_t kWeaponUpdateStart[] = {0x44, 0x88, 0x4C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0x60, 0xFF, 0xFF, 0xFF};
        using WeaponUpdate_t = void(__fastcall *)(uintptr_t *, uintptr_t, uint32_t, uint8_t);
        WeaponUpdate_t WeaponUpdate_original = nullptr;

        uint8_t *NaviBodyFlags(uintptr_t agent) {
            __try {
                const uintptr_t holder = *reinterpret_cast<const uintptr_t *>(agent + 0x9E0);
                const uintptr_t rc     = holder ? *reinterpret_cast<const uintptr_t *>(holder + 8) : 0;
                return rc ? reinterpret_cast<uint8_t *>(rc + 0x84) : nullptr;
            }
            __except (AVATARMP_EXCEPT) {
                return nullptr;
            }
        }

        // The held weapon on the human's hand (docs/re/weapon_bone_attach.md): the weapon update 0x14401D400 sets the
        // weapon's render component from the owner's weapon transform (inst+0x14C0, model space) times the owner
        // instance's world. Once it has run, the matrix is set again: the weapon in the Na'vi's R_handWeapon space,
        // at the human's size, on the human's R_handWeapon (retarget switch weaponattach).
        std::atomic<bool> gWeaponAttach {true};
        constexpr uintptr_t kBoneModelTransformRva = 0x180A660; // (pose, out, bone, instance, -1): a bone's model transform
        constexpr uintptr_t kInstanceWorldRva      = 0x1859AF0; // (instance, out float[16]): the instance's world matrix
        constexpr uintptr_t kWeaponRenderRva       = 0x3598EA0; // (*(weapon+0xA0)): the weapon's render component
        float gLastGrip[16] {};
        bool gHaveGrip = false;
        bool BoneModelRows(uintptr_t instance, int bone, float *rows) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            alignas(16) float t[16] {};
            reinterpret_cast<void *(__fastcall *)(uintptr_t, float *, int, uintptr_t, int)>(base + kBoneModelTransformRva)(instance + 0x11F0, t, bone, instance, -1);
            reinterpret_cast<float *(__fastcall *)(const float *, float *)>(base + kHandTransformToRowsRva)(t, rows);
            return std::isfinite(rows[12]) && std::isfinite(rows[13]) && std::isfinite(rows[14]);
        }
        bool WeaponOnHumanHand(uintptr_t *weapon, uintptr_t navi, uintptr_t human, int naviHand, int humanHand, float scale) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            if (!weapon[0x14]) {
                return false; // no render component yet (the weapon being drawn): the getter reads through it
            }
            __try {
                const uintptr_t rc = reinterpret_cast<uintptr_t(__fastcall *)(uintptr_t)>(base + kWeaponRenderRva)(weapon[0x14]);
                if (!rc) {
                    return false;
                }
                alignas(16) float a[16] {}, hn[16] {}, invHn[16] {}, g[16] {}, hh[16] {}, wh[64] {}, wn[64] {}, m[16] {};
                reinterpret_cast<float *(__fastcall *)(const float *, float *)>(base + kHandTransformToRowsRva)(reinterpret_cast<const float *>(navi + 0x14C0), a);
                if (BoneModelRows(navi, naviHand, hn) && MatInverseAffine(hn, invHn)) {
                    MatMul(a, invHn, g);
                    bool ok = true;
                    for (const float v : g) {
                        ok = ok && std::isfinite(v);
                    }
                    if (ok) {
                        std::memcpy(gLastGrip, g, sizeof(g));
                        gHaveGrip = true;
                    }
                }
                if (!gHaveGrip || !BoneModelRows(human, humanHand, hh)) {
                    return false;
                }
                reinterpret_cast<void *(__fastcall *)(uintptr_t, float *)>(base + kInstanceWorldRva)(human, wh);
                std::memcpy(g, gLastGrip, sizeof(g));
                for (int k = 0; k < 12; ++k) {
                    if (k % 4 != 3) {
                        g[k] *= scale; // the weapon's axes at the human's size
                    }
                }
                g[12] *= scale, g[13] *= scale, g[14] *= scale; // and its grip offset
                if (gWeaponHandFixOn.load(std::memory_order_relaxed) && gWeaponHandFixValid.load(std::memory_order_relaxed)) {
                    float fixed[16];
                    MatMul(g, gWeaponHandFix, fixed);
                    std::memcpy(g, fixed, sizeof(fixed));
                }
                MatMul(g, hh, m);
                MatMul(m, wh, m);
                for (const float v : m) {
                    if (!std::isfinite(v)) {
                        return false;
                    }
                }
                static ULONGLONG at = 0;
                if (GetTickCount64() - at > 3000) {
                    at = GetTickCount64();
                    reinterpret_cast<void *(__fastcall *)(uintptr_t, float *)>(base + kInstanceWorldRva)(navi, wn);
                    float check[16];
                    MatMul(a, wn, check);
                    const float *was = reinterpret_cast<const float *>(reinterpret_cast<uintptr_t>(weapon) + 0x10);
                    Core::Trace("retarget: weapon attach: game %.2f %.2f %.2f, ours for the Na'vi %.2f %.2f %.2f, on the human %.2f %.2f %.2f (human world %.2f %.2f %.2f)", was[12], was[13], was[14],
                        check[12], check[13], check[14], m[12], m[13], m[14], wh[12], wh[13], wh[14]);
                }
                reinterpret_cast<void(__fastcall *)(uintptr_t, const float *)>(base + kSetEntityMatrixRva)(rc, m);
                gWeaponInHandAt.store(GetTickCount64(), std::memory_order_relaxed);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        void __fastcall WeaponUpdateHook(uintptr_t *weapon, uintptr_t a2, uint32_t a3, uint8_t a4) {
            const uintptr_t owner = weapon ? weapon[0] : 0;
            const uintptr_t navi = gFollowSource.load(), human = gFollowTarget.load();
            if (owner && owner == human) {
                // Test: the human NPC's own weapon (retarget switch humanweapon on|off).
                static ULONGLONG at = 0;
                const ULONGLONG now = gWeaponProbe.load(std::memory_order_relaxed) ? GetTickCount64() : 0;
                if (now - at > 5000) {
                    at = now;
                    Core::Trace("retarget: human's own weapon %p update (hidden %d)", reinterpret_cast<void *>(weapon), gHideHumanWeapon.load() ? 1 : 0);
                }
                if (gHideHumanWeapon.load()) {
                    tHideHumanWeapon = true;
                    WeaponUpdate_original(weapon, a2, a3, a4);
                    tHideHumanWeapon = false;
                    return;
                }
            }
            const bool swap = gWeaponOnHuman.load() && owner && owner == navi && human;
            {
                static ULONGLONG at = 0;
                const ULONGLONG now = GetTickCount64();
                if (owner && owner == navi && gWeaponProbe.load(std::memory_order_relaxed) && now - at > 5000) {
                    at = now;
                    Core::Trace("retarget: Na'vi weapon %p update: +0x90 %u, +0xC8 %p, +0xA0 %p, swap %d", reinterpret_cast<void *>(weapon), static_cast<unsigned>(reinterpret_cast<const uint8_t *>(weapon)[0x90]),
                        reinterpret_cast<void *>(weapon[0x19]), reinterpret_cast<void *>(weapon[0x14]), swap ? 1 : 0);
                }
            }
            if (swap) {
                // The hidden Na'vi's body counted as shown for the call (render component flags +0x84, bit 2):
                // the weapon is placed on its hand and shown, then moved onto the human's (SetEntityMatrixHook).
                uint8_t *flags = NaviBodyFlags(owner);
                const uint8_t saved = flags ? *flags : 0;
                if (flags && (saved & 2)) {
                    // Shown (side by side): left as the game places it, measured.
                    tWeaponMeasure = true;
                    WeaponUpdate_original(weapon, a2, a3, a4);
                    tWeaponMeasure = false;
                    return;
                }
                if (flags) {
                    *flags = saved | 2;
                }
                tNaviWeaponUpdate = true;
                float savedRow[16];
                const bool lifted = gWeaponUpdateLift.load() && SwapRootRow(gSourceInstance, gWeaponMainSource, savedRow, true);
                WeaponUpdate_original(weapon, a2, a3, a4);
                if (lifted) {
                    SwapRootRow(gSourceInstance, gWeaponMainSource, savedRow, false);
                }
                tNaviWeaponUpdate = false;
                if (gWeaponAttach.load() && gSourceInstance && gTargetInstance && gEvalSourceWeaponHand >= 0 && gEvalTargetWeaponHand >= 0
                    && WeaponOwnerInstance_original && WeaponOwnerInstance_original(reinterpret_cast<uintptr_t>(weapon)) == gSourceInstance) {
                    WeaponOnHumanHand(weapon, gSourceInstance, gTargetInstance, gEvalSourceWeaponHand, gEvalTargetWeaponHand, gWeaponOnHumanScale.load());
                }
                if (flags) {
                    *flags = saved;
                }
                return;
            }
            WeaponUpdate_original(weapon, a2, a3, a4);
        }

        void __fastcall WeaponAttachHook(uintptr_t attach, uintptr_t instance, const float *entity) {
            const uintptr_t human = gFollowTarget.load();
            if (gWeaponProbe.load(std::memory_order_relaxed)) {
                // Which owners come through (diagnostic, every 5 s, retarget switch weaponprobe).
                static ULONGLONG at = 0;
                static uint32_t calls = 0;
                static uintptr_t seen[6] {};
                ++calls;
                for (auto &v : seen) {
                    if (v == instance) {
                        break;
                    }
                    if (!v) {
                        v = instance;
                        break;
                    }
                }
                const ULONGLONG now = GetTickCount64();
                if (now - at > 5000) {
                    at = now;
                    Core::Trace("retarget: weapon attach: %u calls; instances %p %p %p %p; Na'vi %p, human %p", calls, reinterpret_cast<void *>(seen[0]), reinterpret_cast<void *>(seen[1]),
                        reinterpret_cast<void *>(seen[2]), reinterpret_cast<void *>(seen[3]), reinterpret_cast<void *>(gSourceInstance.load()), reinterpret_cast<void *>(gTargetInstance.load()));
                    calls = 0;
                    std::memset(seen, 0, sizeof(seen));
                }
            }
            if (gWeaponOnHuman.load() && !gWeaponPalette.load() && instance && instance == gSourceInstance && gTargetInstance && human && gFollowSource.load()
                && AttachOnHuman(attach, human, gTargetInstance)) {
                static uint32_t logged = 0;
                if (logged++ % 1800 == 0) {
                    Core::Trace("retarget: the Na'vi's weapon put in the human's hand (attach %p)", reinterpret_cast<void *>(attach));
                }
                return;
            }
            WeaponAttach_original(attach, instance, entity);
        }
    } // namespace

    namespace {
        // The client NPC controller's ground snap (vtable slot 45, 0x143B83D70, docs/re/replica_height_snap.md): after
        // our placement it probes the ground from the server human's height and writes only y, so the human
        // dropped to the ground under us while we climbed and stepped on uneven ground (2026-12-10). Not run for
        // the followed human (controller+0x18 = its agent).
        constexpr uintptr_t kGroundSnapRva        = 0x3B83D70;
        constexpr uint8_t kGroundSnapStart[]      = {0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x48, 0x8D, 0xA8, 0x88};
        using GroundSnap_t                        = void(__fastcall *)(uintptr_t, float, float, bool);
        GroundSnap_t GroundSnap_original          = nullptr;
        std::atomic<bool> gNoGroundSnap {true}; // retarget switch groundsnap off|on (off: not run for the human)

        uintptr_t ControllerAgent(uintptr_t controller) {
            __try {
                return *reinterpret_cast<const uintptr_t *>(controller + 0x18);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        void __fastcall GroundSnapHook(uintptr_t controller, float refY, float dt, bool flag) {
            const uintptr_t human = gFollowTarget.load(std::memory_order_relaxed);
            if (human && gNoGroundSnap.load(std::memory_order_relaxed) && ControllerAgent(controller) == human) {
                return;
            }
            GroundSnap_original(controller, refY, dt, flag);
        }

        // The render component's visibility switch (0x142D23890(rc, visible)): climbing shows the local player's
        // body through it directly, past SetAgentVisible and the hidden check, and the hidden Na'vi showed as a
        // ghost while we climbed. Kept hidden while followed (not side by side).
        constexpr uintptr_t kRenderVisibleRva     = 0x2D23890;
        constexpr uint8_t kRenderVisibleStart[]   = {0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x44, 0x0F, 0xB6, 0x81, 0x84, 0x00, 0x00, 0x00};
        using RenderVisible_t                     = void(__fastcall *)(uintptr_t, bool);
        RenderVisible_t RenderVisible_original    = nullptr;

        uintptr_t RenderComponentOf(uintptr_t agent) {
            __try {
                const uintptr_t holder = *reinterpret_cast<const uintptr_t *>(agent + 0x9E0);
                return holder ? *reinterpret_cast<const uintptr_t *>(holder + 8) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        void __fastcall RenderVisibleHook(uintptr_t rc, bool visible) {
            if (visible && rc && !gSideBySide.load(std::memory_order_relaxed)) {
                const uintptr_t navi = gFollowSource.load(std::memory_order_relaxed);
                if (navi && gFollowTarget.load(std::memory_order_relaxed) && RenderComponentOf(navi) == rc) {
                    static std::atomic<int> traces {0};
                    if (traces.fetch_add(1) < 20) {
                        Core::Trace("retarget: the game showed the hidden Na'vi (climbing?): kept hidden");
                    }
                    return;
                }
            }
            RenderVisible_original(rc, visible);
        }
    } // namespace

    bool InitRetarget() {
        const auto base   = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        for (const auto &[rva, start, size, detour, original, what] :
            {std::tuple {kGroundSnapRva, kGroundSnapStart, sizeof(kGroundSnapStart), reinterpret_cast<void *>(&GroundSnapHook), reinterpret_cast<void **>(&GroundSnap_original), "replica ground snap"},
                std::tuple {kRenderVisibleRva, kRenderVisibleStart, sizeof(kRenderVisibleStart), reinterpret_cast<void *>(&RenderVisibleHook), reinterpret_cast<void **>(&RenderVisible_original), "render visibility switch"}}) {
            const auto at = base + rva;
            const bool ok = std::memcmp(reinterpret_cast<const void *>(at), start, size) == 0 && MH_CreateHook(reinterpret_cast<void *>(at), detour, original) == MH_OK
                         && MH_EnableHook(reinterpret_cast<void *>(at)) == MH_OK;
            Core::Trace("retarget: %s at %p %s", what, reinterpret_cast<void *>(at), ok ? "hooked" : "NOT hooked");
        }
        const auto target = base + kEvalRva;
        if (std::memcmp(reinterpret_cast<const void *>(target), kEvalStart, sizeof(kEvalStart)) != 0) {
            Core::Trace("retarget: animation evaluation does not start as expected: not hooked");
            return false;
        }
        const MH_STATUS status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<void *>(&EvalHook), reinterpret_cast<void **>(&Eval_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("retarget: animation evaluation at %p hooked: %s", reinterpret_cast<void *>(target), status == MH_OK ? "yes" : "no");
        const auto graphEval = base + kGraphEvalRva;
        if (std::memcmp(reinterpret_cast<const void *>(graphEval), kGraphEvalStart, sizeof(kGraphEvalStart)) != 0) {
            Core::Trace("retarget: graph evaluation does not start as expected: not hooked");
            return false;
        }
        const MH_STATUS graphStatus = MH_CreateHook(reinterpret_cast<void *>(graphEval), reinterpret_cast<void *>(&GraphEvalHook), reinterpret_cast<void **>(&GraphEval_original));
        if (graphStatus == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(graphEval));
        }
        Core::Trace("retarget: graph evaluation at %p hooked: %s", reinterpret_cast<void *>(graphEval), graphStatus == MH_OK ? "yes" : "no");
        const auto weaponAttach = base + kWeaponAttachRva;
        if (std::memcmp(reinterpret_cast<const void *>(weaponAttach), kWeaponAttachStart, sizeof(kWeaponAttachStart)) == 0) {
            const MH_STATUS weaponStatus = MH_CreateHook(reinterpret_cast<void *>(weaponAttach), reinterpret_cast<void *>(&WeaponAttachHook), reinterpret_cast<void **>(&WeaponAttach_original));
            if (weaponStatus == MH_OK) {
                MH_EnableHook(reinterpret_cast<void *>(weaponAttach));
            }
            Core::Trace("retarget: weapon attach at %p hooked: %s", reinterpret_cast<void *>(weaponAttach), weaponStatus == MH_OK ? "yes" : "no");
            const auto update = base + kWeaponUpdateRva;
            if (std::memcmp(reinterpret_cast<const void *>(update), kWeaponUpdateStart, sizeof(kWeaponUpdateStart)) == 0) {
                const MH_STATUS updateStatus = MH_CreateHook(reinterpret_cast<void *>(update), reinterpret_cast<void *>(&WeaponUpdateHook), reinterpret_cast<void **>(&WeaponUpdate_original));
                if (updateStatus == MH_OK) {
                    MH_EnableHook(reinterpret_cast<void *>(update));
                }
                Core::Trace("retarget: weapon update at %p hooked: %s; test matrix at %p", reinterpret_cast<void *>(update), updateStatus == MH_OK ? "yes" : "no", static_cast<void *>(gWeaponTest));
            }
            const auto owner = base + kWeaponOwnerInstanceRva;
            if (std::memcmp(reinterpret_cast<const void *>(owner), kWeaponOwnerInstanceStart, sizeof(kWeaponOwnerInstanceStart)) == 0) {
                const MH_STATUS ownerStatus = MH_CreateHook(reinterpret_cast<void *>(owner), reinterpret_cast<void *>(&WeaponOwnerInstanceHook), reinterpret_cast<void **>(&WeaponOwnerInstance_original));
                if (ownerStatus == MH_OK) {
                    MH_EnableHook(reinterpret_cast<void *>(owner));
                }
                Core::Trace("retarget: weapon owner instance at %p hooked: %s", reinterpret_cast<void *>(owner), ownerStatus == MH_OK ? "yes" : "no");
            }
            const auto palette = base + kPaletteBuildRva;
            if (std::memcmp(reinterpret_cast<const void *>(palette), kPaletteBuildStart, sizeof(kPaletteBuildStart)) == 0
                && MH_CreateHook(reinterpret_cast<void *>(palette), reinterpret_cast<void *>(&PaletteBuildHook), reinterpret_cast<void **>(&PaletteBuild_original)) == MH_OK) {
                MH_EnableHook(reinterpret_cast<void *>(palette));
                Core::Trace("retarget: palette builder hooked");
            }
            else {
                Core::Trace("retarget: palette builder does not start as expected: not hooked");
            }
            const auto setMatrix = base + 0x2E021C0;
            const MH_STATUS setStatus = MH_CreateHook(reinterpret_cast<void *>(setMatrix), reinterpret_cast<void *>(&SetEntityMatrixHook), reinterpret_cast<void **>(&SetEntityMatrix_original));
            if (setStatus == MH_OK) {
                MH_EnableHook(reinterpret_cast<void *>(setMatrix));
            }
        }
        else {
            Core::Trace("retarget: weapon attach does not start as expected: not hooked");
        }
        return status == MH_OK && graphStatus == MH_OK;
    }

    namespace {

        // A physics component's key map (0x143E04AC0, read as the game does): the entry of `key`, or -1.
        // The chain walk is bounded: the game fills these maps on its own threads, and a walk caught in
        // the middle followed a broken chain for ever (the game server's tick hung in it, issue #1).
        int FindPhysicsKey(uintptr_t map, uint32_t key) {
            const uint32_t count = *reinterpret_cast<const uint32_t *>(map + 8);
            const uint32_t cap   = *reinterpret_cast<const uint32_t *>(map + 0xC);
            const uintptr_t data = *reinterpret_cast<const uintptr_t *>(map);
            if (!count || !cap || !data || count > 4096 || cap > 4096) {
                return -1;
            }
            const uint64_t h = static_cast<uint64_t>(key) * 0x9E3779B97F4A7C19ull;
            const uint32_t bucket = (static_cast<uint32_t>(h >> 32) ^ static_cast<uint32_t>(h)) % (cap * 2 - 1);
            uint32_t i            = *reinterpret_cast<const uint32_t *>(data + (static_cast<uint64_t>(bucket) + static_cast<uint64_t>(cap) * 0x19) * 4);
            for (int steps = 0; i < count && steps < 256; ++steps) {
                if (*reinterpret_cast<const uint32_t *>(data + static_cast<uint64_t>(i) * 0x60) == key) {
                    return static_cast<int>(i);
                }
                i = *reinterpret_cast<const uint32_t *>(data + static_cast<uint64_t>(cap) * 0x60 + static_cast<uint64_t>(i) * 4);
            }
            return -1;
        }

        // The follower's phantom bodies out of the physics world (docs/re/play_as_human.md 8.3): they
        // pushed our character back in a loop. Done every tick: a key change (stance) puts them back.
        // What 0x143DC1410(physics, false) does, with the bounded lookup above: the active key's bodies
        // (maps +0x90 and +0x80, key +0xA0), each taken out by 0x143430770.
        void DisablePhantoms(uintptr_t agent) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                const uintptr_t controller = *reinterpret_cast<const uintptr_t *>(agent + 0x388);
                const uintptr_t physics    = controller ? *reinterpret_cast<const uintptr_t *>(controller + 0x588) : 0;
                // Another controller kind (an NPC with an activity: the mechanic) has something else
                // there (seen: 0xB446226A): only a heap object pointer is read.
                if (!(physics > 0x10000000 && (physics & 7) == 0 && physics < 0x7FFFFFFFFFFFull)) {
                    return;
                }
                const uint32_t key = *reinterpret_cast<const uint32_t *>(physics + 0xA0);
                if (key == 0xFFFFFFFFu) {
                    return;
                }
                using TakeOut_t = void(__fastcall *)(uintptr_t);
                const auto takeOut = reinterpret_cast<TakeOut_t>(base + 0x3430770);
                for (const uintptr_t map : {physics + 0x90, physics + 0x80}) {
                    const int entry = FindPhysicsKey(map, key);
                    if (entry < 0) {
                        continue;
                    }
                    const uintptr_t list  = *reinterpret_cast<const uintptr_t *>(map) + 8 + static_cast<uint64_t>(entry) * 0x60;
                    const uintptr_t *body = *reinterpret_cast<uintptr_t *const *>(list);
                    const uint32_t bodies = *reinterpret_cast<const uint32_t *>(list + 8);
                    for (uint32_t b = 0; body && b < bodies && b < 64; ++b) {
                        takeOut(body[b]);
                    }
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        // The Na'vi hidden, as photo mode's toggle does (docs/re/play_as_human.md 1.1): every frame, some
        // of the player's controllers show it again.
        std::atomic<uintptr_t> gShowAgain {0}; // the Na'vi to show on its next updates (SetRetargetFollow off)
        std::atomic<int> gShowAgainCount {0};
        std::atomic<bool> gHideByCheck {true}; // retarget switch hidecheck on|off

        void HideAgent(uintptr_t agent, bool hidden) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                reinterpret_cast<void(__fastcall *)(uintptr_t, uint8_t)>(base + 0x3819830)(agent, hidden ? 0 : 1);
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        // What hangs from the Na'vi's body (its weapon: the render component's attached children, *(rc+0x2D8))
        // shown again after the whole Na'vi was hidden: the weapon is held by the human (PlaceWeaponOnHuman).
        void ShowAttached(uintptr_t agent) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                const uintptr_t holder = *reinterpret_cast<const uintptr_t *>(agent + 0x9E0);
                const uintptr_t rc     = holder ? *reinterpret_cast<const uintptr_t *>(holder + 8) : 0;
                const uintptr_t list   = rc ? *reinterpret_cast<const uintptr_t *>(rc + 0x2D8) : 0;
                if (!list || *reinterpret_cast<const int *>(list + 0x3C) == 3) {
                    return;
                }
                const auto show = reinterpret_cast<void(__fastcall *)(uintptr_t, uint8_t, uint8_t)>(base + 0x2E011C0);
                uintptr_t child = *reinterpret_cast<const uintptr_t *>(list + 0x30);
                for (int i = 0; child && i < 32; ++i) {
                    show(child, 1, 0);
                    child = *reinterpret_cast<const uintptr_t *>(child + 0x18);
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        // The Na'vi's own body hidden, what hangs from it (its weapon) left shown: the game's visibility
        // switch for a render component (0x142D23890) without its walk over the attached children
        // (*(rc+0x2D8)), which hid the weapon with the body (play_as_human.md 11.7).
        [[maybe_unused]] void HideBodyOnly(uintptr_t agent) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                const uintptr_t holder = *reinterpret_cast<const uintptr_t *>(agent + 0x9E0);
                const uintptr_t rc     = holder ? *reinterpret_cast<const uintptr_t *>(holder + 8) : 0;
                if (!rc) {
                    return;
                }
                uint8_t &flags = *reinterpret_cast<uint8_t *>(rc + 0x84);
                if ((flags & 0x10) || !(flags & 2)) {
                    return; // locked, or already hidden
                }
                flags &= 0xFD;
                if (!(*reinterpret_cast<const uint8_t *>(rc + 0x86) & 4)) {
                    *reinterpret_cast<uint8_t *>(rc + 0x85) |= 1;
                }
                *reinterpret_cast<uint8_t *>(rc + 0x10) &= 0x7F;
                const uintptr_t scene = *reinterpret_cast<const uintptr_t *>(rc + 0x278);
                if (scene) {
                    reinterpret_cast<void(__fastcall *)(uintptr_t, uintptr_t, uint8_t)>(base + 0x2C2D480)(scene, rc, 0);
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        [[maybe_unused]] void MoveWeaponCarriers(uintptr_t navi, uintptr_t human) {
            const float *nd = nullptr, *hd = nullptr;
            uint32_t nc = 0, hc = 0;
            if (gEvalWeaponCarriers.empty() || !DrawnRaw(navi, &nd, &nc) || !DrawnRaw(human, &hd, &hc)) {
                return;
            }
            __try {
                float *out = const_cast<float *>(nd);
                for (const auto &carrier : gEvalWeaponCarriers) {
                    if (carrier.first < 0 || carrier.first >= static_cast<int>(nc) || carrier.second < 0 || carrier.second >= static_cast<int>(hc)) {
                        continue;
                    }
                    float m[16];
                    std::memcpy(m, hd + carrier.second * 16, sizeof(m));
                    for (int k = 0; k < 12; ++k) {
                        if (k % 4 != 3) {
                            m[k] *= gEvalWeaponCarrierScale; // the three axis rows: the weapon at human size
                        }
                    }
                    std::memcpy(out + carrier.first * 16, m, sizeof(m));
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        // The human's drawn matrices rebuilt from its final local pose (instance+0x2840, row-vector 4x4
        // a bone, 0x50 apart) and its entity matrix (agent+0x40): the NPC's look/aim, applied after the
        // pose on these matrices, turned its upper body toward its own target, more the farther the
        // heading was from 0 (play_as_human.md 11.6).
        // Row-major rows (each row a rotated axis) of a rotation: the inverse of FromRestRows.
        void RowsFromQuat(const Quat &q, float *r) {
            const float x = q.x, y = q.y, z = q.z, w = q.w;
            const float M[3][3] = {{1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)}, {2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)},
                {2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)}};
            for (int j = 0; j < 3; ++j) {
                for (int i = 0; i < 3; ++i) {
                    r[j * 4 + i] = M[i][j];
                }
            }
        }
        // The human's bend bones (upper arms, thighs) set from their main bone and their rest offset to it:
        // the engine's own value for them turned the shoulders on themselves, differently with the heading
        // (retarget switch bendfix on|off).
        std::atomic<bool> gBendFix {true};
        struct BendPair {
            int bend, main;
            Quat rest; // bend's model rest rotation relative to main's: bend = main * rest
        };
        std::vector<BendPair> gBendPairs;
        uintptr_t gBendInstance = 0;
        void PrepareBends(uintptr_t agent, uintptr_t instance) {
            if (instance == gBendInstance) {
                return;
            }
            gBendInstance = instance;
            gBendPairs.clear();
            Reference ref;
            if (!ReadReference(instance, ref)) {
                return;
            }
            for (const auto &names : {std::pair {"L_upperArm_bend01", "L_upperArm"}, std::pair {"R_upperArm_bend01", "R_upperArm"}, std::pair {"L_upperLeg_bend01", "L_upperLeg"},
                     std::pair {"R_upperLeg_bend01", "R_upperLeg"}}) {
                const int bend = BoneIndex(agent, names.first), main = BoneIndex(agent, names.second);
                if (bend >= 0 && main >= 0 && static_cast<size_t>(std::max(bend, main)) < ref.model.size()) {
                    gBendPairs.push_back({bend, main, Normalized(Mul(Conj(ref.model[main]), ref.model[bend]))});
                }
            }
            Core::Trace("retarget: %zu bend bones set from their main bone", gBendPairs.size());
        }

        void RebuildDrawn(uintptr_t agent, uintptr_t instance, const std::vector<int> &parents, const std::vector<int> &order) {
            const float *finalRows = nullptr, *drawn = nullptr;
            uint32_t finalCount = 0, drawnCount = 0;
            if (!agent || !instance || !FinalRaw(instance, &finalRows, &finalCount) || !DrawnRaw(agent, &drawn, &drawnCount) || finalCount != drawnCount
                || parents.size() != finalCount) {
                return;
            }
            static std::vector<float> model;
            model.assign(static_cast<size_t>(finalCount) * 16, 0.0f);
            const auto mul = [](const float *a, const float *b, float *out) { // row-vector: out = a * b
                for (int r = 0; r < 4; ++r) {
                    for (int c = 0; c < 4; ++c) {
                        out[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c] + a[r * 4 + 3] * b[12 + c];
                    }
                }
            };
            __try {
                float entity[16];
                std::memcpy(entity, reinterpret_cast<const void *>(agent + 0x40), sizeof(entity));
                const bool bendFix = gBendFix.load();
                if (bendFix) {
                    PrepareBends(agent, instance);
                }
                for (const int b : order) {
                    float local[16];
                    std::memcpy(local, finalRows + b * 20, sizeof(local));
                    const int p = parents[b];
                    if (p < 0) {
                        std::memcpy(model.data() + b * 16, local, sizeof(local));
                    }
                    else {
                        mul(local, model.data() + p * 16, model.data() + b * 16);
                    }
                    if (!bendFix) {
                        continue;
                    }
                    for (const BendPair &pair : gBendPairs) {
                        if (pair.bend != b || pair.main < 0 || static_cast<uint32_t>(pair.main) >= finalCount) {
                            continue;
                        }
                        // The main bone's model matrix (a sibling, maybe not built yet: same parent chain).
                        float mainModel[16], mainLocal[16];
                        std::memcpy(mainLocal, finalRows + pair.main * 20, sizeof(mainLocal));
                        const int mp = parents[pair.main];
                        if (mp < 0) {
                            std::memcpy(mainModel, mainLocal, sizeof(mainModel));
                        }
                        else {
                            mul(mainLocal, model.data() + mp * 16, mainModel);
                        }
                        float *m = model.data() + b * 16;
                        const float scale = Length3(m);
                        const Quat q = Normalized(Mul(Normalized(FromRestRows(mainModel)), pair.rest));
                        RowsFromQuat(q, m);
                        for (int k = 0; k < 12; ++k) {
                            if (k % 4 != 3) {
                                m[k] *= scale;
                            }
                        }
                    }
                }
                gTargetModel = model;
                float *out = const_cast<float *>(drawn);
                for (uint32_t b = 0; b < finalCount; ++b) {
                    mul(model.data() + b * 16, entity, out + b * 16);
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        // A named animation variable's value inside an NPC's variable object
        // (*(*(*(agent+0x1A8)+0x508)+0x18), 0x2B90 bytes; records: name at +0x08, value at +0x1C;
        // docs/re/animation.md 1): its address, or 0.
        uintptr_t NpcVariable(uintptr_t agent, const char *name) {
            const size_t length = std::strlen(name);
            __try {
                const uintptr_t x    = *reinterpret_cast<const uintptr_t *>(agent + 0x1A8);
                const uintptr_t set  = x ? *reinterpret_cast<const uintptr_t *>(x + 0x508) : 0;
                const uintptr_t vars = set ? *reinterpret_cast<const uintptr_t *>(set + 0x18) : 0;
                if (!vars) {
                    return 0;
                }
                const char *bytes = reinterpret_cast<const char *>(vars);
                for (size_t at = 8; at + length + 1 < 0x2B90; ++at) {
                    if (bytes[at] == name[0] && std::memcmp(bytes + at, name, length) == 0 && bytes[at + length] == 0) {
                        return vars + at - 8 + 0x1C;
                    }
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
            return 0;
        }

        // The NPC's aim and look directions (world space) held straight ahead of it: left to its AI they
        // stayed where the NPC itself would aim, and its upper body turned that way, more the farther our
        // heading was from that direction (play_as_human.md 11.6).
        std::atomic<bool> gHoldSpeed {true}; // retarget switch holdspeed on|off: the graph's MovementSpeed held at 0
        void HoldAimAhead(uintptr_t agent, float heading) {
            static uintptr_t cachedAgent = 0, aim = 0, look = 0, weapon = 0, speed = 0;
            if (agent != cachedAgent) {
                cachedAgent = agent;
                aim         = NpcVariable(agent, "AimVector");
                look        = NpcVariable(agent, "LookAtVector");
                weapon      = NpcVariable(agent, "NPC Weapon");
                speed       = NpcVariable(agent, "MovementSpeed");
                Core::Trace("retarget: NPC aim vector at %p, look vector at %p", reinterpret_cast<void *>(aim), reinterpret_cast<void *>(look));
            }
            const float ahead[3] = {std::sin(heading), 0.0f, std::cos(heading)};
            __try {
                if (aim) {
                    std::memcpy(reinterpret_cast<void *>(aim), ahead, sizeof(ahead));
                }
                if (look) {
                    std::memcpy(reinterpret_cast<void *>(look), ahead, sizeof(ahead));
                }
                // Its own graph kept at rest: moved along with us, it believed it ran (5 m/s) and played
                // its NPC locomotion, side steps and turns by the angle between where it went and where
                // it faced, legs crossing more the farther the heading (and even with the retarget off).
                if (speed && gHoldSpeed.load()) {
                    *reinterpret_cast<float *>(speed) = 0.0f;
                }
                if (weapon && gNoNpcWeapon.load()) {
                    *reinterpret_cast<int32_t *>(weapon) = 0;
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        bool ReadPlace(uintptr_t agent, float position[3], float *heading) {
            __try {
                std::memcpy(position, reinterpret_cast<const void *>(agent + 0x94), 12);
                *heading = *reinterpret_cast<const float *>(agent + 0xA0);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    void SetRetargetFollow(uintptr_t serverTarget, uintptr_t serverSource) {
        // The retarget's target must be the followed NPC's own client agent: another human picked by
        // config (pick) left that NPC's replica on our place with its own animation and weapon, drawn
        // through the retargeted one (a rifle along a leg, a twisted torso at some headings, 2026-12-09).
        if (serverTarget && gTargetForFollow && gSourceForFollow) {
            EntityGuid server, client;
            const bool same = ReadEntityGuid(serverTarget, &server) && ReadEntityGuid(gTargetForFollow, &client) && server == client;
            if (!same) {
                if (const uintptr_t replica = AnimatedAgentOfEntity(serverTarget, gSourceForFollow); replica) {
                    Core::Trace("retarget: follow: %p is not server %p's client agent, %p is: retargeted onto it", reinterpret_cast<void *>(gTargetForFollow),
                        reinterpret_cast<void *>(serverTarget), reinterpret_cast<void *>(replica));
                    SetRetargetTest(replica, gSourceForFollow, gScale);
                }
                else {
                    Core::Trace("retarget: follow: %p is not server %p's client agent, and none found", reinterpret_cast<void *>(gTargetForFollow), reinterpret_cast<void *>(serverTarget));
                }
            }
        }
        const uintptr_t wasSource = gFollowSource.load();
        gServerTarget = serverTarget;
        gServerSource = serverSource;
        {
            std::lock_guard lock(gMutex);
            gFollowTarget = serverTarget ? gTargetForFollow : 0;
            gFollowSource = serverTarget ? gSourceForFollow : 0;
        }
        // The Na'vi shown again once it is no longer followed: an update already past the check hid it
        // after an earlier show (back to the Na'vi left it invisible), so its next updates show it too.
        if (!serverTarget && wasSource) {
            HideAgent(wasSource, false);
            gShowAgain      = wasSource;
            gShowAgainCount = 30;
        }
        ForceHumanCamera(serverTarget != 0); // the third-person camera brought down to a human's size
        Core::Trace("retarget: follow %s (server %p on %p; client %p on %p)", serverTarget ? "on" : "off", reinterpret_cast<void *>(serverTarget), reinterpret_cast<void *>(serverSource),
            reinterpret_cast<void *>(gFollowTarget.load()), reinterpret_cast<void *>(gFollowSource.load()));
    }

    void RetargetServerTick() {
        const uintptr_t target = gServerTarget.load(), source = gServerSource.load();
        float at[3] {}, heading = 0.0f;
        // The Na'vi as drawn (the client agent), not our server agent: that one's heading was tens of
        // degrees off the drawn one, the human's server agent took it, and the NPC turned its upper body
        // to it (aim, look), worse the farther from heading 0 (play_as_human.md 11.6).
        const uintptr_t drawnSource = gFollowSource.load();
        if (!gServerFollow.load()) {
            return;
        }
        if (target && drawnSource && ReadPlace(drawnSource, at, &heading)) {
            // With its movement component's pose too: it kept putting the server agent back on the
            // ground (navigation), and the human dropped when we climbed or jumped, then teleported.
            PlaceAgent(target, at, heading + gYawOffset.load());
            DisablePhantoms(target);
            return;
        }
        if (target && source && ReadPlace(source, at, &heading)) {
            PlaceEntity(target, at, heading);
            // Its phantoms out of the server's physics too: on our place, they pushed our character,
            // which the game then put on top of what it was climbing.
            DisablePhantoms(target);
        }
    }

    void SetRetargetInstances(uintptr_t targetInstance, uintptr_t sourceInstance) {
        std::lock_guard evalLock(gEvalMutex);
        gTargetInstance = targetInstance;
        gSourceInstance = sourceInstance;
        gSourceRotations.clear();
        gEvalApplied = 0;
        Core::Trace("retarget: instances set by hand: target %p, source %p; mode switch at %p", reinterpret_cast<void *>(targetInstance), reinterpret_cast<void *>(sourceInstance),
            static_cast<void *>(&gRetargetMode));
    }

    void SetRetargetNoNpcWeapon(bool on) {
        gNoNpcWeapon = on;
        Core::Trace("retarget: NPC weapon variable held at none: %s", on ? "on" : "off");
    }

    namespace {
        // Test: the per-entity simulation update (0x142C38C40: cloth and secondary motion). simskip: not run
        // for entities whose context holds the followed human's agent; simprobe: traced.
        using SimUpdate_t = void(__fastcall *)(uintptr_t, uintptr_t);
        SimUpdate_t SimUpdate_original = nullptr;
        std::atomic<bool> gSimProbe {false}, gSimSkip {false};
        std::atomic<uint32_t> gSimSkipped {0};
        void __fastcall SimUpdateHook(uintptr_t a1, uintptr_t a2) {
            const uintptr_t human = gFollowTarget.load();
            bool ours = false;
            if (human && (gSimSkip.load() || gSimProbe.load())) {
                for (uintptr_t off = 0; off < 0x900 && !ours; off += 8) {
                    uintptr_t v = 0;
                    if (ReadPointer(a2 + off, &v) && v == human) {
                        ours = true;
                    }
                }
            }
            if (ours && gSimProbe.load()) {
                static ULONGLONG at = 0;
                const ULONGLONG now = GetTickCount64();
                if (now - at > 3000) {
                    at = now;
                    Core::Trace("retarget: sim update for the human: %p %p (skipped %u)", reinterpret_cast<void *>(a1), reinterpret_cast<void *>(a2), gSimSkipped.load());
                }
            }
            if (ours && gSimSkip.load()) {
                ++gSimSkipped;
                return;
            }
            SimUpdate_original(a1, a2);
        }
        bool HookSimUpdate() {
            static int state = 0;
            if (state == 0) {
                const auto target = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + 0x2C38C40;
                const bool ok = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<void *>(&SimUpdateHook), reinterpret_cast<void **>(&SimUpdate_original)) == MH_OK
                                && MH_EnableHook(reinterpret_cast<void *>(target)) == MH_OK;
                state = ok ? 1 : 2;
                Core::Trace("retarget: sim update hooked: %s", ok ? "yes" : "no");
            }
            return state == 1;
        }
    } // namespace

    // Test: the objects attached to an agent's render component (*(rc+0x2D8) list, as ShowAttached walks):
    // listed, or one of them shown or hidden (index, 0x2E011C0).
    int AttachedObjects(uintptr_t agent, int index, int show, uintptr_t *out, int max) {
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        int n = 0;
        __try {
            const uintptr_t holder = *reinterpret_cast<const uintptr_t *>(agent + 0x9E0);
            const uintptr_t rc     = holder ? *reinterpret_cast<const uintptr_t *>(holder + 8) : 0;
            const uintptr_t list   = rc ? *reinterpret_cast<const uintptr_t *>(rc + 0x2D8) : 0;
            if (!list) {
                return -1;
            }
            uintptr_t child = *reinterpret_cast<const uintptr_t *>(list + 0x30);
            for (int i = 0; child && i < 64; ++i) {
                if (n < max) {
                    out[n] = child;
                }
                ++n;
                if (i == index && show >= 0) {
                    reinterpret_cast<void(__fastcall *)(uintptr_t, uint8_t, uint8_t)>(base + 0x2E011C0)(child, static_cast<uint8_t>(show), 0);
                }
                child = *reinterpret_cast<const uintptr_t *>(child + 0x18);
            }
        }
        __except (AVATARMP_EXCEPT) {
            return -2;
        }
        return n;
    }

    namespace {
        bool CopyBonePositions(const Bones &bones, float *positions, int n) {
            __try {
                for (int b = 0; b < n; ++b) {
                    for (int k = 0; k < 3; ++k) {
                        positions[b * 3 + k] = bones.matrices[b * 16 + 12 + k] + bones.sector[k];
                    }
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    // Debug overlay (retarget switch skel on|off): the target's drawn bones in world space, and their parents.
    std::atomic<bool> gSkeletonOverlay {false};
    int RetargetSkeleton(float *positions, int *parents, int max) {
        if (!gSkeletonOverlay.load() || !gTargetForFollow) {
            Core::Trace("retarget: skeleton overlay: switch %d, target %p", gSkeletonOverlay.load(), reinterpret_cast<void *>(gTargetForFollow));
            return 0;
        }
        const uintptr_t base    = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const float sectorScale = *reinterpret_cast<const float *>(base + kSectorScaleRva);
        Bones bones {};
        if (!ReadBones(gTargetForFollow, bones, sectorScale)) {
            Core::Trace("retarget: skeleton overlay: bones of %p not read", reinterpret_cast<void *>(gTargetForFollow));
            return 0;
        }
        const int n = std::min(bones.count, max);
        {
            std::lock_guard evalLock(gEvalMutex);
            for (int b = 0; b < n; ++b) {
                parents[b] = b < static_cast<int>(gEvalTargetParents.size()) ? gEvalTargetParents[b] : -1;
            }
        }
        return CopyBonePositions(bones, positions, n) ? n : 0;
    }

    void SetRetargetSpread(float metres) {
        gArmSpread = metres;
    }

    void SetRetargetLift(int bone, float offset) {
        gLiftOffset = offset;
        gLiftBone   = bone;
    }
    void SetRetargetSwitch(const char *name, bool on) {
        if (std::strcmp(name, "server") == 0) {
            gServerFollow = on;
        }
        else if (std::strcmp(name, "aim") == 0) {
            gHoldAim = on;
        }
        else if (std::strcmp(name, "npcweapon") == 0) {
            gHideNpcWeapon = !on;
        }
        else if (std::strcmp(name, "outfit") == 0) {
            gOutfitFollow = on;
        }
        else if (std::strcmp(name, "simprobe") == 0) {
            HookSimUpdate();
            gSimProbe = on;
        }
        else if (std::strcmp(name, "simskip") == 0) {
            HookSimUpdate();
            gSimSkip = on;
        }
        else if (std::strcmp(name, "iklegs") == 0) {
            gIkLegs = on;
        }
        else if (std::strcmp(name, "holdspeed") == 0) {
            gHoldSpeed = on;
        }
        else if (std::strcmp(name, "humanweapon") == 0) {
            gHideHumanWeapon = !on;
        }
        else if (std::strcmp(name, "skel") == 0) {
            gSkeletonOverlay = on;
        }
        else if (std::strcmp(name, "thighroll") == 0) {
            gThighKeepRoll = on;
        }
        else if (std::strcmp(name, "thighcomp") == 0) {
            gThighCompensate = on;
        }
        else if (std::strcmp(name, "ik") == 0) {
            gIkOn = on;
        }
        else if (std::strcmp(name, "drawncopy") == 0) {
            gDrawnCopy = on;
        }
        else if (std::strcmp(name, "roottrans") == 0) {
            gWriteRootTranslations = on;
        }
        else if (std::strcmp(name, "hidetail") == 0) {
            gHideTail = on;
        }
        else if (std::strcmp(name, "keepweapon") == 0) {
            gKeepNpcWeapon = on;
        }
        else if (std::strcmp(name, "hidecheck") == 0) {
            gHideByCheck = on;
        }
        else if (std::strcmp(name, "bendfix") == 0) {
            gBendFix = on;
        }
        else if (std::strcmp(name, "ikroll") == 0) {
            gIkKeepRoll = on;
        }
        else if (std::strncmp(name, "wbone", 5) == 0) {
            gWeaponBoneTest = on ? std::atoi(name + 5) : -1;
        }
        else if (std::strcmp(name, "weaponaway") == 0) {
            gHideSourceWeapon = on;
        }
        else if (std::strcmp(name, "weaponhand") == 0) {
            gWeaponOnHuman = on;
        }
        else if (std::strncmp(name, "wlift", 5) == 0) {
            gWeaponLiftTest = on ? std::atoi(name + 5) : 0;
        }
        else if (std::strncmp(name, "wpalin", 6) == 0) { // before "wpal", which it starts with
            gPalInputLift = on ? std::atoi(name + 6) : -1;
        }
        else if (std::strncmp(name, "wpal", 4) == 0) {
            gPalBoneTest = on ? std::atoi(name + 4) : -1;
        }
        else if (std::strcmp(name, "wupdlift") == 0) {
            gWeaponUpdateLift = on;
        }
        else if (std::strncmp(name, "steplog", 7) == 0) {
            gStepLog = on ? std::max(1, std::atoi(name + 7)) : 0;
        }
        else if (std::strncmp(name, "handsfwd", 8) == 0) {
            gHandsForward = on ? static_cast<float>(std::atoi(name + 8)) / 100.0f : 0.0f;
        }
        else if (std::strncmp(name, "handsup", 7) == 0) {
            gHandsUp = on ? static_cast<float>(std::atoi(name + 7)) / 100.0f : 0.0f;
        }
        else if (std::strcmp(name, "lefthand") == 0) {
            gLeftOnWeapon = on;
        }
        else if (std::strcmp(name, "groundsnap") == 0) {
            gNoGroundSnap = !on;
        }
        else if (std::strcmp(name, "weaponfix") == 0) {
            gWeaponHandFixOn = on;
        }
        else if (std::strcmp(name, "weaponattach") == 0) {
            gWeaponAttach = on;
        }
        else if (std::strcmp(name, "weaponpal") == 0) {
            gWeaponPalette = on;
        }
        else if (std::strcmp(name, "weaponfinal") == 0) {
            gWeaponFinal = on;
        }
        else if (std::strcmp(name, "weaponbyhand") == 0) {
            gWeaponByHand = on;
        }
        else if (std::strcmp(name, "gripwrite") == 0) {
            gGripWrite = on;
        }
        else if (std::strcmp(name, "weapongrip") == 0) {
            gWeaponGrip = on;
        }
        else if (std::strcmp(name, "weaponprobe") == 0) {
            gWeaponProbe = on;
        }
        Core::Trace("retarget: %s %s", name, on ? "on" : "off");
    }

    void SetRetargetRebuild(bool on) {
        gRebuildDrawn = on;
        Core::Trace("retarget: drawn matrices rebuilt from the pose: %s", on ? "on" : "off");
    }

    void SetRetargetYawOffset(float degrees) {
        gYawOffset = degrees / 57.2958f;
        Core::Trace("retarget: human turned %.0f degrees from the source", degrees);
    }

    void SetRetargetSideBySide(bool on) {
        gSideBySide = on;
        Core::Trace("retarget: side by side %s", on ? "on" : "off");
    }

    void SetRetargetOnly(const std::vector<int> &bones) {
        std::vector<char> allowed;
        if (!bones.empty()) {
            allowed.assign(2048, 0);
            for (const int bone : bones) {
                if (bone >= 0 && bone < 2048) {
                    allowed[bone] = 1;
                }
            }
        }
        std::lock_guard evalLock(gEvalMutex);
        gEvalAllowed = allowed;
        Core::Trace("retarget: only %zu bones (0: all)", bones.size());
    }

    void SetRetargetMode(uint32_t mode) {
        std::lock_guard evalLock(gEvalMutex);
        if (mode >= 100) {
            gDebugBone = static_cast<int>(mode) - 100; // retarget mode 100+bone: trace that bone
            return;
        }
        gRetargetMode = mode;
        Core::Trace("retarget: mode %u", mode);
    }

    bool RetargetSkeletonReady(uintptr_t agent) {
        std::vector<std::pair<int, int>> map;
        return agent && ReadNameMap(agent, map) && map.size() >= 50;
    }

    void SetRetargetTest(uintptr_t target, uintptr_t source, float scale) {
        std::lock_guard lock(gMutex);
        gTarget = target;
        gSource = source;
        gScale  = scale > 0.05f && scale < 5.0f ? scale : 0.72f;
        gFrames = 0;
        if (target && source) {
            BuildPairs(target, source);
        }
        std::vector<int> excluded, weaponBones;
        std::vector<ExtraParent> extraParents;
        std::vector<std::pair<int, int>> mainChildren; // {bone, main child}, target indices
        if (target) {
            // Limbs only: the trunk (pelvis, spine, neck, head) takes the source's motion from its rest as
            // it is, so the human keeps a human posture; the Na'vi's forward neck and long back, copied as
            // directions, raised its shoulders and tipped its head back (play_as_human.md 11.6).
            static const char *const kMainChildren[][2] = {{"C_pelvis", "C_spine_01"}, {"C_spine_01", "C_spine_02"}, {"C_spine_02", "C_spine_03"}, {"C_spine_03", "C_spine_04"},
                {"C_spine_04", "C_neck_01"}, {"C_neck_01", "C_neck_02"}, {"C_neck_02", "C_head"}, {"L_shoulder", "L_upperArm"}, {"R_shoulder", "R_upperArm"},
                {"L_upperArm", "L_lowerArm"}, {"R_upperArm", "R_lowerArm"}, {"L_lowerArm", "L_hand"}, {"R_lowerArm", "R_hand"}, {"L_hand", "L_fingerMiddleBase_01"},
                {"R_hand", "R_fingerMiddleBase_01"}, {"L_upperLeg", "L_lowerLeg"}, {"R_upperLeg", "R_lowerLeg"}, {"L_lowerLeg", "L_foot"}, {"R_lowerLeg", "R_foot"},
                {"L_foot", "L_toeBase"}, {"R_foot", "R_toeBase"}, {"L_toeBase", "L_toe_End"}, {"R_toeBase", "R_toe_End"}};
            for (const auto &names : kMainChildren) {
                const int bone = BoneIndex(target, names[0]), child = BoneIndex(target, names[1]);
                if (bone >= 0 && child >= 0) {
                    mainChildren.emplace_back(bone, child);
                }
            }
            // The fingers: each joint aims the next one.
            for (const char *side : {"L", "R"}) {
                for (const char *finger : {"Thumb", "Index", "Middle", "Pinky", "Ring"}) {
                    char names[6][48];
                    std::snprintf(names[0], sizeof(names[0]), "%s_finger%sBase_01", side, finger);
                    for (int j = 1; j <= 3; ++j) {
                        std::snprintf(names[j], sizeof(names[j]), "%s_finger%s_0%d", side, finger, j);
                    }
                    std::snprintf(names[4], sizeof(names[4]), "%s_finger%s_End", side, finger);
                    int previous = -1;
                    for (int j = 0; j <= 4; ++j) {
                        const int bone = BoneIndex(target, names[j]);
                        if (bone < 0) {
                            continue;
                        }
                        if (previous >= 0) {
                            mainChildren.emplace_back(previous, bone);
                        }
                        previous = bone;
                    }
                }
            }
            static const char *const kExtraParents[][2] = {{"L_fingerThumb_01", "L_fingerThumbBase_01"}, {"R_fingerThumb_01", "R_fingerThumbBase_01"}};
            for (const auto &names : kExtraParents) {
                const int bone = BoneIndex(target, names[0]), parent = BoneIndex(target, names[1]);
                if (bone >= 0 && parent >= 0 && BoneIndex(source, names[1]) < 0) {
                    extraParents.push_back({bone, parent});
                }
            }
            static const char *const kWeaponBones[] = {"C_weaponMain", "C_weaponAttachmentChest", "C_weaponAttachmentWorld", "L_handWeapon", "R_handWeapon", "L_weaponAttachmentHand", "R_weaponAttachmentHand"};
            for (const char *name : kWeaponBones) {
                if (const int bone = BoneIndex(target, name); bone >= 0) {
                    weaponBones.push_back(bone);
                }
            }
            static const char *const kHelpers[] = {"C_neck_twist01", "C_neck_twist02", "C_neck_bend01", "L_lowerArm_twist01", "L_lowerArm_twist02", "L_lowerArm_twist03",
                "R_lowerArm_twist01", "R_lowerArm_twist02", "R_lowerArm_twist03", "L_upperArm_twist01", "L_upperArm_twist02", "R_upperArm_twist01", "R_upperArm_twist02",
                "L_upperArm_bend01", "R_upperArm_bend01", "L_lowerLeg_twist01", "L_lowerLeg_twist02", "L_lowerLeg_twist03", "R_lowerLeg_twist01", "R_lowerLeg_twist02",
                "R_lowerLeg_twist03", "L_upperLeg_twist01", "L_upperLeg_twist02", "R_upperLeg_twist01", "R_upperLeg_twist02", "L_upperLeg_bend01", "R_upperLeg_bend01"};
            for (const char *name : kHelpers) {
                if (const int bone = BoneIndex(target, name); bone >= 0) {
                    excluded.push_back(bone);
                }
            }
            Core::Trace("retarget: %zu twist/bend bones left to the target", excluded.size());
        }
        const uintptr_t targetInstance = target ? FindInstance(target) : 0;
        const uintptr_t sourceInstance = source ? FindInstance(source) : 0;
        {
            std::lock_guard evalLock(gEvalMutex);
            gTargetInstance = targetInstance;
            gSourceInstance = sourceInstance;
            gSourceRotations.clear();
            // Twist and bend bones left to the target's own post-processing (it works them out from
            // the main bones): copied, they were the Na'vi's split of a twist over other bones.
            gEvalPairs.clear();
            for (const Pair &pair : gPairs) {
                if (std::find(excluded.begin(), excluded.end(), pair.target) == excluded.end()) {
                    gEvalPairs.push_back(pair);
                }
            }
            gEvalSourceRest             = gSourceRest;
            gEvalTargetRest             = gTargetRest;
            gEvalTargetRestTranslations = gTargetRestTranslations;
            gEvalHeightRatio            = gHeightRatio;
            gEvalTargetPelvis           = gTargetPelvis;
            gEvalWeaponBones            = weaponBones;
            gEvalWeaponTree.clear();
            {
                std::vector<int> parents;
                if (targetInstance && ReadParents(targetInstance, parents)) {
                    for (size_t b = 0; b < parents.size(); ++b) {
                        for (int p = static_cast<int>(b), guard = 0; p >= 0 && guard < 64; p = parents[p], ++guard) {
                            if (std::find(weaponBones.begin(), weaponBones.end(), p) != weaponBones.end()) {
                                gEvalWeaponTree.push_back(static_cast<int>(b));
                                break;
                            }
                        }
                    }
                }
                Core::Trace("retarget: %zu weapon bones kept as the NPC's own", gEvalWeaponTree.size());
            }
            // World retarget: both skeletons' parents, the pairs by target bone, each paired bone's
            // main child (the one its rest correction aims: the spine over the legs, the neck over the
            // shoulders, the middle finger over the others; else its farthest paired child).
            ReadParents(sourceInstance, gEvalSourceParents);
            ReadParents(targetInstance, gEvalTargetParents);
            gEvalSourceOrder = TopologicalOrder(gEvalSourceParents);
            gEvalTargetOrder = TopologicalOrder(gEvalTargetParents);
            gEvalTargetToSource.assign(gEvalTargetParents.size(), -1);
            for (const Pair &pair : gEvalPairs) {
                if (pair.target >= 0 && pair.target < static_cast<int>(gEvalTargetToSource.size()) && pair.source >= 0 && pair.source < static_cast<int>(gEvalSourceParents.size())) {
                    gEvalTargetToSource[pair.target] = pair.source;
                }
            }
            // The human's ring finger has no Na'vi counterpart (three fingers and a thumb): it follows the
            // Na'vi's middle finger, else it kept the NPC's pose while the others moved.
            for (const char *side : {"L", "R"}) {
                for (const char *joint : {"Base_01", "_01", "_02", "_03"}) {
                    char ring[48], middle[48];
                    std::snprintf(ring, sizeof(ring), "%s_fingerRing%s", side, joint);
                    std::snprintf(middle, sizeof(middle), "%s_fingerMiddle%s", side, joint);
                    const int t = target ? BoneIndex(target, ring) : -1, sb = source ? BoneIndex(source, middle) : -1;
                    if (t >= 0 && sb >= 0 && t < static_cast<int>(gEvalTargetToSource.size()) && gEvalTargetToSource[t] < 0) {
                        gEvalTargetToSource[t] = sb;
                    }
                }
            }
            // The weapon's world attachment root follows the Na'vi's weapon about (jumps of 60-90 degrees):
            // left to the human.
            // The weapon bones too: on the Na'vi's, they pushed the coat out at the right hip (bisected
            // by bone groups, 2026-11-28); held weapons will be attached separately.
            if (target) {
                for (const char *name : {"C_weaponAttachmentWorld", "C_weaponMain", "C_weaponAttachmentChest", "L_handWeapon", "R_handWeapon", "L_handWeapon_End",
                         "R_handWeapon_End", "L_weaponAttachmentHand", "R_weaponAttachmentHand"}) {
                    const int bone = BoneIndex(target, name);
                    if (bone >= 0 && bone < static_cast<int>(gEvalTargetToSource.size())) {
                        gEvalTargetToSource[bone] = -1;
                    }
                }
            }
            // Helper bones (expand, driver, twist, bend) are never copied: they stay fixed on their
            // parent as the game keeps them. Copied, an expand bone was set against its bend parent's
            // pose before the engine put the bend back on the main bone, and the skin it carries
            // pinched (thighs, upper arms, back: play_as_human.md 11.6).
            if (target) {
                static const char *const kBases[] = {"C_spine_01", "C_spine_02", "C_spine_03", "C_spine_04", "C_neck", "C_neck_01", "C_neck_02", "C_head", "C_pelvis",
                    "L_shoulder", "R_shoulder", "L_upperArm", "R_upperArm", "L_lowerArm", "R_lowerArm", "L_hand", "R_hand", "L_upperLeg", "R_upperLeg", "L_lowerLeg", "R_lowerLeg",
                    "L_foot", "R_foot", "L_toeBase", "R_toeBase", "L_toe", "R_toe"};
                static const char *const kSuffixes[] = {"expand", "driver", "twist", "bend"};
                size_t dropped = 0;
                for (const char *base : kBases) {
                    for (const char *suffix : kSuffixes) {
                        for (int k = 1; k <= 5; ++k) {
                            char name[64];
                            std::snprintf(name, sizeof(name), "%s_%s%02d", base, suffix, k);
                            const int bone = BoneIndex(target, name);
                            if (bone >= 0 && bone < static_cast<int>(gEvalTargetToSource.size()) && gEvalTargetToSource[bone] >= 0) {
                                gEvalTargetToSource[bone] = -1;
                                ++dropped;
                            }
                        }
                    }
                }
                // The fingers' helpers.
                for (const char *side : {"L", "R"}) {
                    for (const char *finger : {"Thumb", "Index", "Middle", "Ring", "Pinky"}) {
                        for (const char *joint : {"Base_01", "_01", "_02", "_03"}) {
                            for (const char *suffix : kSuffixes) {
                                for (int k = 1; k <= 2; ++k) {
                                    char name[64];
                                    std::snprintf(name, sizeof(name), "%s_finger%s%s_%s%02d", side, finger, joint, suffix, k);
                                    const int bone = BoneIndex(target, name);
                                    if (bone >= 0 && bone < static_cast<int>(gEvalTargetToSource.size()) && gEvalTargetToSource[bone] >= 0) {
                                        gEvalTargetToSource[bone] = -1;
                                        ++dropped;
                                    }
                                }
                            }
                        }
                    }
                }
                Core::Trace("retarget: %zu helper bones left on their parents", dropped);
            }
            gEvalSourceWeaponBones.clear();
            if (source) {
                for (const char *name : {"C_weaponMain", "C_weaponAttachmentChest", "C_weaponAttachmentWorld", "L_weaponAttachmentHand", "R_weaponAttachmentHand",
                         "L_handWeapon", "R_handWeapon"}) {
                    if (const int bone = BoneIndex(source, name); bone >= 0) {
                        gEvalSourceWeaponBones.push_back(bone);
                    }
                }
            }
            gWeaponMainSource = source ? BoneIndex(source, "C_weaponAttachmentWorld") : -1;
            gWeaponBackSource[0] = source ? BoneIndex(source, "C_weaponMain") : -1;
            gWeaponBackSource[1] = source ? BoneIndex(source, "C_weaponAttachmentChest") : -1;
            gWeaponChestSource = source ? BoneIndex(source, "C_spine_04") : -1;
            gWeaponChestTarget = target ? BoneIndex(target, "C_spine_04") : -1;
            gWeaponHasLast     = false;
            gEvalWeaponCarriers.clear();
            if (target && source) {
                for (const char *name : {"L_handWeapon", "R_handWeapon", "L_weaponAttachmentHand", "R_weaponAttachmentHand", "C_weaponAttachmentChest", "C_weaponMain",
                         "C_weaponAttachmentWorld"}) {
                    const int sb = BoneIndex(source, name), tb = BoneIndex(target, name);
                    if (sb >= 0 && tb >= 0) {
                        gEvalWeaponCarriers.emplace_back(sb, tb);
                    }
                }
                Core::Trace("retarget: %zu weapon carrier bones", gEvalWeaponCarriers.size());
            }
            gEvalNoTwistRest.assign(gEvalTargetParents.size(), Quat {0, 0, 0, 0});
            {
                const float *ref = nullptr;
                uint32_t refCount = 0;
                if (targetInstance && ReferenceRaw(targetInstance, &ref, &refCount)) {
                    for (const char *name : {"L_foot", "R_foot"}) {
                        const int bone = target ? BoneIndex(target, name) : -1;
                        if (bone >= 0 && bone < static_cast<int>(refCount) && bone < static_cast<int>(gEvalNoTwistRest.size())) {
                            float e[24];
                            std::memcpy(e, ref + bone * 24, sizeof(e));
                            gEvalNoTwistRest[bone] = Normalized(FromPose(e + 4));
                        }
                    }
                }
            }
            gEvalLimbs.clear();
            gEvalIkSkip.assign(gEvalTargetParents.size(), 0);
            if (target && source) {
                static const char *const kLimbs[][3] = {{"L_upperLeg", "L_lowerLeg", "L_foot"}, {"R_upperLeg", "R_lowerLeg", "R_foot"},
                    {"R_upperArm", "R_lowerArm", "R_hand"}, {"L_upperArm", "L_lowerArm", "L_hand"}}; // right before left: the left hand can follow it
                for (const auto &names : kLimbs) {
                    Limb limb;
                    limb.upper  = BoneIndex(target, names[0]);
                    limb.lower  = BoneIndex(target, names[1]);
                    limb.end    = BoneIndex(target, names[2]);
                    limb.sUpper = BoneIndex(source, names[0]);
                    limb.sLower = BoneIndex(source, names[1]);
                    limb.sEnd   = BoneIndex(source, names[2]);
                    limb.foot   = std::strstr(names[2], "foot") != nullptr;
                    limb.side   = limb.foot ? -1 : names[2][0] == 'L' ? 0 : 1;
                    if (limb.upper >= 0 && limb.lower >= 0 && limb.end >= 0 && limb.sUpper >= 0 && limb.sLower >= 0 && limb.sEnd >= 0) {
                        gEvalLimbs.push_back(limb);
                        gEvalIkSkip[limb.upper] = gEvalIkSkip[limb.lower] = 1;
                    }
                }
                Core::Trace("retarget: %zu limbs for the chain IK", gEvalLimbs.size());
            }
            gEvalLimbRoot.assign(gEvalTargetParents.size(), 0);
            for (const char *name : {"C_spine_01", "C_spine_02", "C_spine_03", "C_spine_04", "C_neck_01", "C_neck_02", "L_shoulder", "R_shoulder", "L_upperArm", "R_upperArm",
                     "L_upperLeg", "R_upperLeg", "L_lowerLeg", "R_lowerLeg", "L_lowerArm", "R_lowerArm", "L_foot", "R_foot", "L_toeBase", "R_toeBase", "L_hand", "R_hand"}) {
                const int bone = target ? BoneIndex(target, name) : -1;
                if (bone >= 0 && bone < static_cast<int>(gEvalLimbRoot.size())) {
                    gEvalLimbRoot[bone] = 1;
                }
            }
            gEvalMainChild.assign(gEvalTargetParents.size(), -1);
            for (const auto &names : mainChildren) {
                if (names.first >= 0 && names.first < static_cast<int>(gEvalMainChild.size())) {
                    gEvalMainChild[names.first] = names.second;
                }
            }
            // No rest correction: the two skeletons' bone frames agree (the local copy looked right),
            // so each target bone takes its source bone's model-space rotation as it is. (The array at
            // instance+0x2840 read as a rest pose is the current final local pose: 11.6.)
            // Rest corrections from the reference poses: C = conj(sourceRestModel) * targetRestModel keeps
            // each bone's roll as the target's rest has it; its direction is put back on the source's
            // by its main child (WorldRetarget). The plain world copy twisted the human's pelvis 25
            // degrees about itself (play_as_human.md 11.6).
            gEvalCorrections.assign(gEvalTargetParents.size(), Quat {0, 0, 0, 1});
            gEvalChildTarget.assign(gEvalTargetParents.size() * 3, 0.0f);
            gEvalChildSource.assign(gEvalTargetParents.size() * 3, 0.0f);
            {
                Reference sourceRef, targetRef;
                if (ReadReference(sourceInstance, sourceRef) && ReadReference(targetInstance, targetRef) && sourceRef.model.size() == gEvalSourceParents.size()
                    && targetRef.model.size() == gEvalTargetParents.size()) {
                    for (size_t b = 0; b < gEvalTargetToSource.size(); ++b) {
                        const int sb = gEvalTargetToSource[b];
                        if (sb < 0) {
                            continue;
                        }
                        gEvalCorrections[b] = Normalized(Mul(Conj(sourceRef.model[sb]), targetRef.model[b]));
                        const int child = gEvalMainChild[b];
                        const int sourceChild = child >= 0 ? gEvalTargetToSource[child] : -1;
                        if (child >= 0 && sourceChild >= 0) {
                            std::memcpy(gEvalChildTarget.data() + b * 3, targetRef.local.data() + child * 3, sizeof(float) * 3);
                            std::memcpy(gEvalChildSource.data() + b * 3, sourceRef.local.data() + sourceChild * 3, sizeof(float) * 3);
                        }
                    }
                    // The head is aimed by its up axis: the human's C_head_target on the Na'vi's C_head_Target
                    // (both straight up the head at rest). From the rest alone it looked up (the Na'vi
                    // carries its head forward).
                    const int head = target ? BoneIndex(target, "C_head") : -1, headUp = target ? BoneIndex(target, "C_head_target") : -1;
                    const int sourceHeadUp = source ? BoneIndex(source, "C_head_Target") : -1;
                    if (head >= 0 && headUp >= 0 && sourceHeadUp >= 0 && static_cast<size_t>(sourceHeadUp) * 3 + 2 < sourceRef.local.size()
                        && static_cast<size_t>(headUp) * 3 + 2 < targetRef.local.size() && static_cast<size_t>(head) < gEvalLimbRoot.size()) {
                        std::memcpy(gEvalChildTarget.data() + head * 3, targetRef.local.data() + headUp * 3, sizeof(float) * 3);
                        std::memcpy(gEvalChildSource.data() + head * 3, sourceRef.local.data() + sourceHeadUp * 3, sizeof(float) * 3);
                        gEvalLimbRoot[head] = 1;
                    }
                    {
                        const int sh = source ? BoneIndex(source, "R_handWeapon") : -1, th = target ? BoneIndex(target, "R_handWeapon") : -1;
                        if (sh >= 0 && th >= 0 && static_cast<size_t>(sh) < sourceRef.model.size() && static_cast<size_t>(th) < targetRef.model.size()) {
                            // weapon = Hn * G and Hh = Hn * corr, so weapon = Hh * conj(corr) * G: rows G x rows(conj(corr)) x Hh.
                            const Quat corr = Normalized(Mul(Conj(sourceRef.model[sh]), targetRef.model[th]));
                            float fix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
                            RowsFromQuat(Conj(corr), fix);
                            std::memcpy(gWeaponHandFix, fix, sizeof(fix));
                            gWeaponHandFixValid = true;
                            Core::Trace("retarget: weapon hand rest turn Na'vi -> human: %.0f degrees", 2.0f * std::acos(std::min(1.0f, std::fabs(corr.w))) * 57.2958f);
                        }
                    }
                    Core::Trace("retarget: reference poses read: source %zu, target %zu", sourceRef.model.size(), targetRef.model.size());
                }
                else {
                    Core::Trace("retarget: reference poses not read (source %zu, target %zu): plain world copy", sourceRef.model.size(), targetRef.model.size());
                }
            }
            gEvalCorrectionsReady = true;
            gEvalTargetMarker     = target ? BoneIndex(target, "Marker") : -1;
            gEvalSourceWeaponHand = source ? BoneIndex(source, "R_handWeapon") : -1;
            gEvalTargetWeaponHand = target ? BoneIndex(target, "R_handWeapon") : -1;
            gEvalSourcePelvis     = source ? BoneIndex(source, "C_pelvis") : -1;
            gEvalSourceFeet[0]    = source ? BoneIndex(source, "L_foot") : -1;
            gEvalSourceFeet[1]    = source ? BoneIndex(source, "R_foot") : -1;
            gEvalSourceMarker = source ? BoneIndex(source, "Marker") : -1;
            gEvalSourceAgent  = source;
            gEvalTargetAgent  = target;
            gEvalSourceRootOf.assign(gEvalSourceParents.size(), -1);
            for (size_t b = 0; b < gEvalSourceParents.size(); ++b) {
                int root = static_cast<int>(b);
                for (int guard = 0; guard < 512 && gEvalSourceParents[root] >= 0; ++guard) {
                    root = gEvalSourceParents[root];
                }
                gEvalSourceRootOf[b] = root;
            }
            Core::Trace("retarget: world mode: %zu source parents, %zu target parents, %zu main children", gEvalSourceParents.size(), gEvalTargetParents.size(), mainChildren.size());
            gEvalExtraParents           = extraParents;
            gEvalSourceLeg[0]           = source ? BoneIndex(source, "L_lowerLeg") : -1;
            gEvalSourceLeg[1]           = source ? BoneIndex(source, "L_foot") : -1;
            gEvalTargetLeg[0]           = target ? BoneIndex(target, "L_lowerLeg") : -1;
            gEvalTargetLeg[1]           = target ? BoneIndex(target, "L_foot") : -1;
            gEvalWeaponScale            = gScale;
            gEvalSourceRoot             = gPairs.empty() ? -1 : gPairs.front().source; // the root marker
            gSourceTranslations.clear();
            gEvalApplied = 0;
        }
        gTargetForFollow = target;
        gSourceForFollow = source;
        gTarget          = 0; // the matrix copy (11.1: not the drawn pose) is off
        Core::Trace("retarget: test %s (target %p, source %p, scale %.2f)", target ? "on" : "off", reinterpret_cast<void *>(target), reinterpret_cast<void *>(source), gScale);
    }

    namespace {
        bool CopyBone(uintptr_t agent, int bone, float *out) {
            __try {
                const uintptr_t state = *reinterpret_cast<const uintptr_t *>(agent + kCharState);
                const uintptr_t pose  = state ? *reinterpret_cast<const uintptr_t *>(state + kPose) : 0;
                const float *m        = pose ? *reinterpret_cast<float *const *>(pose) : nullptr;
                if (!m || bone < 0 || bone >= *reinterpret_cast<const int *>(pose + 8)) {
                    return false;
                }
                std::memcpy(out, m + bone * 16, sizeof(float) * 16);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    void RetargetBeforeUpdate(uintptr_t agent) {
        if (!agent) {
            return;
        }
        // The human on the Na'vi's place before its update too: the update works out the world-space
        // matrices its cloth and attachments use from where it stands then; placed only after, they
        // stayed at its lagging network position while the body was drawn on ours (play_as_human.md 11.7).
        if (agent == gFollowTarget.load() && !gSideBySide.load()) {
            float at[3] {}, heading = 0.0f;
            if (ReadPlace(gFollowSource.load(), at, &heading)) {
                PlaceEntity(agent, at, heading + gYawOffset.load());
                if (gHoldAim.load()) {
                    HoldAimAhead(agent, heading + gYawOffset.load());
                }
            }
        }
    }

    void RetargetAfterUpdate(uintptr_t agent) {
        if (!agent) {
            return;
        }
        if (agent == gShowAgain.load() && agent != gFollowSource.load() && gShowAgainCount.load() > 0) {
            HideAgent(agent, false);
            if (--gShowAgainCount == 0) {
                gShowAgain = 0;
            }
        }
        if (agent == gFollowSource.load()) {
            if (gSideBySide.load()) {
                HideAgent(agent, false);
            }
            else {
                // Whole Na'vi hidden, what hangs from it too: hiding the body alone (HideBodyOnly, for the
                // weapon) left its braid and tail drawn about the human (dark shapes on its legs and
                // shoulder, by camera angle), and did not show the weapon anyway.
                if (gHideByCheck.load()) {
                    // Hidden through the game's hiding check only (SetAgentVisible): side by side, hidden
                    // that way, the human was clean where, hidden also through the setter every frame, the
                    // Na'vi's tail and braid showed over it at some body orientations (2026-12-09).
                    SetAgentVisible(agent, false);
                }
                else {
                    HideAgent(agent, true);
                }
                if (gWeaponOnHuman.load()) {
                    ShowAttached(agent);
                }
            }
        }
        if (agent == gEvalTargetAgent.load(std::memory_order_relaxed) || agent == gEvalSourceAgent.load(std::memory_order_relaxed)) {
            std::lock_guard evalLock(gEvalMutex);
            if (agent && agent == gEvalTargetAgent) {
                CopyDrawn(agent, gTargetSnapshot);
            }
            if (agent && agent == gEvalSourceAgent) {
                CopyDrawn(agent, gSourceSnapshot);
                if (gStepLog.load(std::memory_order_relaxed) > 0) {
                    // Diagnostic (retarget switch steplog<frames>): heights per frame, entity against drawn body.
                    gStepLog.fetch_sub(1);
                    float place[3] {}, heading = 0.0f, human[3] {};
                    ReadPlace(agent, place, &heading);
                    ReadPlace(gFollowTarget.load(), human, &heading);
                    const size_t n = gSourceSnapshot.size() / 16;
                    const float markerY = gEvalSourceMarker >= 0 && static_cast<size_t>(gEvalSourceMarker) < n ? gSourceSnapshot[gEvalSourceMarker * 16 + 13] : 0.0f;
                    const float pelvisY = gEvalSourcePelvis >= 0 && static_cast<size_t>(gEvalSourcePelvis) < n ? gSourceSnapshot[gEvalSourcePelvis * 16 + 13] : 0.0f;
                    const float footY   = gEvalSourceFeet[0] >= 0 && static_cast<size_t>(std::max(gEvalSourceFeet[0], gEvalSourceFeet[1])) < n
                                            ? std::min(gSourceSnapshot[gEvalSourceFeet[0] * 16 + 13], gSourceSnapshot[gEvalSourceFeet[1] * 16 + 13]) : 0.0f;
                    const size_t hn     = gTargetSnapshot.size() / 16;
                    const float hPelvis = gEvalTargetPelvis >= 0 && static_cast<size_t>(gEvalTargetPelvis) < hn ? gTargetSnapshot[gEvalTargetPelvis * 16 + 13] : 0.0f;
                    Core::Trace("steps: entity %.3f %.3f %.3f | drawn marker y %.3f pelvis y %.3f low foot y %.3f | human entity %.3f %.3f %.3f drawn pelvis y %.3f", place[0], place[1], place[2], markerY, pelvisY,
                        footY, human[0], human[1], human[2], hPelvis);
                }
                ProbeWeaponHand(agent, gSourceInstance);
                WeaponPlaceFromDrawn(agent, gFollowTarget.load());
                float place[3] {};
                ReadPlace(agent, place, &gSourceSnapshotHeading);
                // Moving its weapon bones' drawn matrices onto the human did not move its weapon (tried
                // 2026-11-28: the weapon is not drawn from them); MoveWeaponCarriers is kept unused.
            }
        }
        // The human's replica on the Na'vi's place, every frame (after its own update, before drawing).
        if (agent == gFollowTarget.load()) {
            float at[3] {}, heading = 0.0f;
            if (ReadPlace(gFollowSource.load(), at, &heading)) {
                if (gSideBySide.load()) {
                    // 1.5 m to the source's right, to see both poses together.
                    at[0] += 1.5f * std::cos(heading);
                    at[2] -= 1.5f * std::sin(heading);
                }
                PlaceEntity(agent, at, heading + gYawOffset.load());
            }
            DisablePhantoms(agent);
            if (gRebuildDrawn.load()) {
                std::lock_guard evalLock(gEvalMutex);
                RebuildDrawn(agent, gTargetInstance, gEvalTargetParents, gEvalTargetOrder);
            }
        }
    }
} // namespace AvatarMP::Game
