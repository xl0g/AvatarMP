#include <utils/safe_win32.h>

#include "retarget.h"
#include "camera.h"

#include "human_camera.h"
#include "human_look.h"
#include "player_clone.h"
#include "server_world.h"

#include "core/crash.h"
#include "core/trace.h"
#include "sdk/agent.h"
#include "sdk/call.h"
#include "sdk/guard.h"
#include "sdk/patterns.h"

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
        float gScale      = 0.72f;
        std::vector<Pair> gPairs; // shared bones, by index in each skeleton
        int gSourcePelvis = -1, gTargetPelvis = -1;
        uintptr_t gTargetForFollow = 0, gSourceForFollow = 0; // the last SetRetargetTest's client agents

        // The skeleton's sorted {name id, bone} pairs (global name ids): where they are, or false.
        bool FindNameMap(uintptr_t agent, const int **pairs, uint32_t *count) {
            __try {
                const uintptr_t holder = SDK::C_Agent::From(agent)->GetSkeletonSource()->GetHolder();
                if (!holder) {
                    return false;
                }
                const uintptr_t skeleton = SDK::Call<uintptr_t(uintptr_t, uint32_t)>(SDK::Addresses().Skeleton_Of, holder, 0);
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
            __try {
                const uintptr_t state = SDK::AddressOf(SDK::C_Agent::From(agent)->GetCharacterState());
                const uintptr_t pose  = state ? SDK::AddressOf(SDK::At<SDK::C_CharacterState>(state)->GetPose()) : 0;
                return pose ? SDK::Call<int(uintptr_t, const char *)>(SDK::Addresses().Pose_BoneIndex, pose, name) : -1;
            }
            __except (AVATARMP_EXCEPT) {
                return -1;
            }
        }

        // The skeleton's rest local transforms (*(res+0x2840), 4x4 per bone, 0x143D99AF0) as rotations.
        bool ReadRestMatrices(uintptr_t agent, std::vector<float> &out, uint32_t count) {
            const float *rest    = nullptr;
            __try {
                const uintptr_t holder = SDK::C_Agent::From(agent)->GetSkeletonSource()->GetHolder();
                const uintptr_t skeleton     = holder ? SDK::Call<uintptr_t(uintptr_t, uint32_t)>(SDK::Addresses().Skeleton_Of, holder, 0) : 0;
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
                const uintptr_t state = SDK::AddressOf(SDK::C_Agent::From(agent)->GetCharacterState());
                const uintptr_t pose  = state ? SDK::AddressOf(SDK::At<SDK::C_CharacterState>(state)->GetPose()) : 0;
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

    } // namespace

    // --- The animated pose: the animation instance's local pose after its evaluation ---
    namespace {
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
        std::vector<Quat> gSourceWorld, gTargetWorld;
        std::vector<char> gEvalAllowed;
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
        // The human's pose follows the Na'vi's one frame at a time. Both agents update on worker threads in
        // any order, so an evaluation found either this frame's snapshot or the last one: the human's pose
        // stood still for a frame, then jumped two (saccades). With the previous snapshot kept, each
        // evaluation takes the one after the last it used (switch posebuffer; counted either way).
        std::vector<float> gSourceSnapshotPrev;
        float gSourceSnapshotPrevHeading = 0.0f;
        uint64_t gSourceSnapshotSeq      = 0; // snapshots taken
        uint64_t gSourceSeqUsed          = 0; // the one the last evaluation used
        std::atomic<bool> gPoseBuffer {true};
        // The Na'vi's place with each snapshot, for the human's: read live, it was this frame's or the
        // last one's by thread order (the human 0 or 1 frame behind, standing still or jumping).
        float gSourcePlace[3] {}, gSourcePlacePrev[3] {};
        uint64_t gPlacedSeq   = 0;        // the snapshot the human was last placed from
        float gHumanPlace[4] {};          // that place (x y z heading), for the human's after-update too
        bool gHumanPlaceValid = false;
        uint32_t gPlaceNew = 0, gPlaceRepeated = 0, gPlaceSkipped = 0;
        uint32_t gPoseNew = 0, gPoseRepeated = 0, gPoseSkipped = 0, gPoseBuffered = 0;
        ULONGLONG gPoseTracedAt = 0;
        std::vector<float> gSourcePositions; // the source's model-space bone positions, 3 a bone
        // The root markers. The Na'vi's pelvis is a root beside its marker, the human's hangs from
        // its marker; the Na'vi's marker (turns, root motion) is drawn over its whole model, so the
        // human's takes it and the Na'vi's other trees get it in front (play_as_human.md 11.5).
        int gEvalTargetMarker = -1, gEvalSourceMarker = -1;
        int gEvalSourceWeaponHand = -1, gEvalTargetWeaponHand = -1; // R_handWeapon in each skeleton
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
                const uintptr_t state = SDK::AddressOf(SDK::C_Agent::From(agent)->GetCharacterState());
                const uintptr_t pose  = state ? SDK::AddressOf(SDK::At<SDK::C_CharacterState>(state)->GetPose()) : 0; // -> {float4x4 *; u32 count}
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
            // Both under gEvalMutex: read in place. The one after the last used when two came since (gPoseBuffer).
            const uint64_t latestSeq = gSourceSnapshotSeq;
            const bool usePrev       = gPoseBuffer.load(std::memory_order_relaxed) && gSourceSeqUsed != 0 && latestSeq >= gSourceSeqUsed + 2 &&
                                 gSourceSnapshotPrev.size() == gSourceSnapshot.size();
            const std::vector<float> &sourceDrawn = usePrev ? gSourceSnapshotPrev : gSourceSnapshot;
            {
                const uint64_t used = usePrev ? latestSeq - 1 : latestSeq;
                if (gSourceSeqUsed != 0) {
                    if (used == gSourceSeqUsed) {
                        ++gPoseRepeated;
                    }
                    else {
                        ++gPoseNew;
                        gPoseSkipped += used > gSourceSeqUsed + 1 ? static_cast<uint32_t>(used - gSourceSeqUsed - 1) : 0;
                    }
                }
                gPoseBuffered += usePrev ? 1 : 0;
                gSourceSeqUsed = used;
                const ULONGLONG now = GetTickCount64();
                if (now - gPoseTracedAt >= 5000) {
                    if (gPoseTracedAt != 0) {
                        Core::Trace("retarget: Na'vi pose per evaluation in 5 s: %u new, %u repeated, %u skipped; %u from the kept one; human placed %u new, %u repeated, %u skipped (posebuffer %s)",
                            gPoseNew, gPoseRepeated, gPoseSkipped, gPoseBuffered, gPlaceNew, gPlaceRepeated, gPlaceSkipped, gPoseBuffer.load() ? "on" : "off");
                    }
                    gPoseTracedAt = now;
                    gPoseNew = gPoseRepeated = gPoseSkipped = gPoseBuffered = 0;
                    gPlaceNew = gPlaceRepeated = gPlaceSkipped = 0;
                }
            }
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
                const float heading = usePrev ? gSourceSnapshotPrevHeading : gSourceSnapshotHeading;
                const float c = std::cos(heading), sn = std::sin(heading);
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

        // The held weapon on the human's hand (retarget switch weaponhand).
        int gWeaponMainSource = -1; // the Na'vi's C_weaponAttachmentWorld
        int gWeaponChestSource = -1, gWeaponChestTarget = -1;
        std::atomic<uintptr_t> gFollowTarget {0}, gFollowSource {0}; // client agents
        // A form follows (game/forms.h SetFormFollow): placed only, no bone retarget, its own graph left alone
        // (no aim or speed held: it plays its own locomotion from its server agent's move orders).
        std::atomic<bool> gFormFollow {false};
        std::atomic<bool> gFormOwnHeading {false}; // a form's replica keeps its own heading (its plan's), placed on the Na'vi
        std::atomic<bool> gFormPilot {false};      // a form's replica drawn natively (the Na'vi is put on it instead)
        std::atomic<float> gFormLift {0.0f}; // m: a flying form above the Na'vi on foot (SetFormFollowLift)
        // The weapon hand's rest axes from the Na'vi's to the human's (rows of conj(Qn) * Qh, rotation only): the
        // two skeletons' R_handWeapon bones are not oriented alike, and the grip measured in the Na'vi's hand
        // turned the weapon in the human's (2026-12-10). retarget switch weaponfix on|off.
        float gWeaponHandFix[16] {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        std::atomic<bool> gWeaponHandFixValid {false};
        std::atomic<bool> gWeaponHandFixOn {true};
        std::atomic<int> gStepLog {0};

        void __fastcall EvalHook(uintptr_t instance, uintptr_t frame, uintptr_t a3, uintptr_t a4) {
            Eval_original(instance, frame, a3, a4);
            NoteSeen(instance);
            // Only the source and the target are ours: the other instances of the world leave without the lock.
            if (instance != gSourceInstance.load(std::memory_order_relaxed) && instance != gTargetInstance.load(std::memory_order_relaxed)) {
                return;
            }
            std::lock_guard lock(gEvalMutex);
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
        // retarget switch driveflags: the followed human's root-motion drive flags cleared after our
        // placement, so its own plan segments never move it off the Na'vi for a frame (human_stutter.md 2).
        std::atomic<bool> gClearDriveFlags {false};
        std::atomic<uint32_t> gDriveFlagFrames {0}, gDriveCheckedFrames {0};
        std::atomic<bool> gHoldAim {true};          // retarget aim on|off: the NPC's aim/look vectors held ahead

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
            const bool byHand = gEvalSourceWeaponHand >= 0 && gEvalTargetWeaponHand >= 0; // from the hands, else the chests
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
                if (gWeaponOnHuman.load() && gFollowSource.load()) {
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
                SDK::C_AgentController *controller = SDK::C_Agent::From(agent)->GetController();
                return controller ? controller->GetAnimationInstance() : 0;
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
            SDK::Try([&] { state = SDK::AddressOf(SDK::C_Agent::From(agent)->GetCharacterState()); });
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
        using WeaponAttach_t = void(__fastcall *)(uintptr_t, uintptr_t, const float *);
        WeaponAttach_t WeaponAttach_original = nullptr;

        bool AttachOnHuman(uintptr_t attach, uintptr_t humanAgent, uintptr_t humanInstance) {
            __try {
                if (*reinterpret_cast<const int *>(attach + 8) < 0) {
                    return false;
                }
                const uintptr_t weapon = *reinterpret_cast<const uintptr_t *>(attach);
                if (!weapon) {
                    return false;
                }
                float hand[16] {}, entity[16] {}, world[16] {};
                SDK::Call<float *(uintptr_t, float *)>(SDK::Addresses().Transform_ToRows, humanInstance + 0x14C0, hand);
                std::memcpy(entity, &SDK::C_Agent::From(humanAgent)->GetMatrix(), sizeof(entity));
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
                SDK::Call<void(uintptr_t, const float *)>(SDK::Addresses().Entity_SetMatrix, weapon, world);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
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

        // The human NPC's own weapon sent 100 m down during its update (retarget switch humanweapon off).
        thread_local bool tHideHumanWeapon = false;
        std::atomic<bool> gHideHumanWeapon {false};

        // Row-vector 4x4 matrices: out = a * b, and the inverse of an affine one.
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

        thread_local bool tNaviWeaponUpdate = false;
        void ProbeWeaponEntity(uintptr_t entity) {
            __try {
                const uintptr_t inst = SDK::Call<uintptr_t(uintptr_t, uintptr_t)>(SDK::Addresses().Skeleton_Of, entity, 0);
                if (!inst) {
                    Core::Trace("retarget: weapon entity %p: no instance", reinterpret_cast<void *>(entity));
                    return;
                }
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
            if (tNaviWeaponUpdate && gWeaponProbe.load(std::memory_order_relaxed) && reinterpret_cast<uintptr_t>(_ReturnAddress()) == SDK::Addresses().Weapon_UpdateSetMatrixReturn) {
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
            __try {
                float hand[16] {}, entity[16] {};
                SDK::Call<float *(uintptr_t, float *)>(SDK::Addresses().Transform_ToRows, instance + 0x14C0, hand);
                std::memcpy(entity, &SDK::C_Agent::From(agent)->GetMatrix(), sizeof(entity));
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
            static ULONGLONG at = 0;
            const ULONGLONG now = GetTickCount64();
            if (now - at > 5000) {
                at = now;
                std::lock_guard lock(gProbeMutex);
                Core::Trace("retarget: probe: hand %.2f %.2f %.2f", gProbeHand[0], gProbeHand[1], gProbeHand[2]);
                for (auto &h : gProbeHits) {
                    if (h.caller) {
                        Core::Trace("retarget: probe: entity %p placed there by %llX, %u times", reinterpret_cast<void *>(h.entity),
                            static_cast<unsigned long long>(h.caller - SDK::GameBase() + 0x140000000ull), h.count);
                    }
                    h = {};
                }
            }
        }

        // The weapon's update (0x14401D400) asks its owner's animation instance here (0x143F966A0, its only
        // caller) and places the weapon from that instance's weapon hand (+0x14C0) and world matrix. For the
        // hidden Na'vi's weapon, the human's instance is given: the weapon follows the human's hand.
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
            if (instance && gWeaponOnHuman.load() && instance == gSourceInstance && gTargetInstance && gFollowSource.load() && gFollowTarget.load()) {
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

        // The held weapon's update (0x14401D400: weapon, ..., ...): *weapon is its owner agent, read for the
        // owner's render visibility (hidden owner: hidden weapon) and the hand to place it on. For the hidden
        // Na'vi's weapon, the human is its owner for the call.
        using WeaponUpdate_t = void(__fastcall *)(uintptr_t *, uintptr_t, uint32_t, uint8_t);
        WeaponUpdate_t WeaponUpdate_original = nullptr;

        uint8_t *NaviBodyFlags(uintptr_t agent) {
            __try {
                const uintptr_t holder = SDK::AddressOf(SDK::C_Agent::From(agent)->GetRenderHolder());
                const uintptr_t rc     = holder ? SDK::At<SDK::C_RenderHolder>(holder)->GetRenderComponent() : 0;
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
        float gLastGrip[16] {};
        bool gHaveGrip = false;
        bool BoneModelRows(uintptr_t instance, int bone, float *rows) {
            alignas(16) float t[16] {};
            SDK::Call<void *(uintptr_t, float *, int, uintptr_t, int)>(SDK::Addresses().Pose_BoneModelTransform, instance + 0x11F0, t, bone, instance, -1);
            SDK::Call<float *(const float *, float *)>(SDK::Addresses().Transform_ToRows, t, rows);
            return std::isfinite(rows[12]) && std::isfinite(rows[13]) && std::isfinite(rows[14]);
        }
        bool WeaponOnHumanHand(uintptr_t *weapon, uintptr_t navi, uintptr_t human, int naviHand, int humanHand, float scale) {
            if (!weapon[0x14]) {
                return false; // no render component yet (the weapon being drawn): the getter reads through it
            }
            __try {
                const uintptr_t rc = SDK::Call<uintptr_t(uintptr_t)>(SDK::Addresses().Weapon_RenderComponent, weapon[0x14]);
                if (!rc) {
                    return false;
                }
                alignas(16) float a[16] {}, hn[16] {}, invHn[16] {}, g[16] {}, hh[16] {}, wh[64] {}, wn[64] {}, m[16] {};
                SDK::Call<float *(const float *, float *)>(SDK::Addresses().Transform_ToRows, reinterpret_cast<const float *>(navi + 0x14C0), a);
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
                SDK::Call<void *(uintptr_t, float *)>(SDK::Addresses().AnimInstance_World, human, wh);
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
                    SDK::Call<void *(uintptr_t, float *)>(SDK::Addresses().AnimInstance_World, navi, wn);
                    float check[16];
                    MatMul(a, wn, check);
                    const float *was = reinterpret_cast<const float *>(reinterpret_cast<uintptr_t>(weapon) + 0x10);
                    Core::Trace("retarget: weapon attach: game %.2f %.2f %.2f, ours for the Na'vi %.2f %.2f %.2f, on the human %.2f %.2f %.2f (human world %.2f %.2f %.2f)", was[12], was[13], was[14],
                        check[12], check[13], check[14], m[12], m[13], m[14], wh[12], wh[13], wh[14]);
                }
                SDK::Call<void(uintptr_t, const float *)>(SDK::Addresses().Entity_SetMatrix, rc, m);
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
                    // Shown (side by side): left as the game places it.
                    WeaponUpdate_original(weapon, a2, a3, a4);
                    return;
                }
                if (flags) {
                    *flags = saved | 2;
                }
                tNaviWeaponUpdate = true;
                WeaponUpdate_original(weapon, a2, a3, a4);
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
            if (gWeaponOnHuman.load() && instance && instance == gSourceInstance && gTargetInstance && human && gFollowSource.load()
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
        using GroundSnap_t                        = void(__fastcall *)(uintptr_t, float, float, bool);
        GroundSnap_t GroundSnap_original          = nullptr;
        std::atomic<bool> gNoGroundSnap {true}; // retarget switch groundsnap off|on (off: not run for the human)

        uintptr_t ControllerAgent(uintptr_t controller) {
            __try {
                return SDK::At<SDK::C_AgentController>(controller)->GetAgent();
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        void __fastcall GroundSnapHook(uintptr_t controller, float refY, float dt, bool flag) {
            const uintptr_t human = gFollowTarget.load(std::memory_order_relaxed);
            if (human && gNoGroundSnap.load(std::memory_order_relaxed) && !(gFormFollow.load(std::memory_order_relaxed) && gFormPilot.load(std::memory_order_relaxed)) && ControllerAgent(controller) == human) {
                return;
            }
            GroundSnap_original(controller, refY, dt, flag);
        }

        // The render component's visibility switch (0x142D23890(rc, visible)): climbing shows the local player's
        // body through it directly, past SetAgentVisible and the hidden check, and the hidden Na'vi showed as a
        // ghost while we climbed. Kept hidden while followed (not side by side).
        using RenderVisible_t                     = void(__fastcall *)(uintptr_t, bool);
        RenderVisible_t RenderVisible_original    = nullptr;

        uintptr_t RenderComponentOf(uintptr_t agent) {
            __try {
                const uintptr_t holder = SDK::AddressOf(SDK::C_Agent::From(agent)->GetRenderHolder());
                return holder ? SDK::At<SDK::C_RenderHolder>(holder)->GetRenderComponent() : 0;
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
        for (const auto &[at, detour, original, what] :
            {std::tuple {SDK::Addresses().NpcController_GroundSnap, reinterpret_cast<void *>(&GroundSnapHook), reinterpret_cast<void **>(&GroundSnap_original), "replica ground snap"},
                std::tuple {SDK::Addresses().RenderComponent_SetVisible, reinterpret_cast<void *>(&RenderVisibleHook), reinterpret_cast<void **>(&RenderVisible_original), "render visibility switch"}}) {
            const bool ok = at != 0 && MH_CreateHook(reinterpret_cast<void *>(at), detour, original) == MH_OK
                         && MH_EnableHook(reinterpret_cast<void *>(at)) == MH_OK;
            Core::Trace("retarget: %s at %p %s", what, reinterpret_cast<void *>(at), ok ? "hooked" : "NOT hooked");
        }
        const auto target = SDK::Addresses().Animation_Evaluate;
        if (target == 0) {
            Core::Trace("retarget: animation evaluation does not start as expected: not hooked");
            return false;
        }
        const MH_STATUS status = MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<void *>(&EvalHook), reinterpret_cast<void **>(&Eval_original));
        if (status == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(target));
        }
        Core::Trace("retarget: animation evaluation at %p hooked: %s", reinterpret_cast<void *>(target), status == MH_OK ? "yes" : "no");
        const auto graphEval = SDK::Addresses().Animation_GraphEvaluate;
        if (graphEval == 0) {
            Core::Trace("retarget: graph evaluation does not start as expected: not hooked");
            return false;
        }
        const MH_STATUS graphStatus = MH_CreateHook(reinterpret_cast<void *>(graphEval), reinterpret_cast<void *>(&GraphEvalHook), reinterpret_cast<void **>(&GraphEval_original));
        if (graphStatus == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(graphEval));
        }
        Core::Trace("retarget: graph evaluation at %p hooked: %s", reinterpret_cast<void *>(graphEval), graphStatus == MH_OK ? "yes" : "no");
        const auto weaponAttach = SDK::Addresses().Weapon_Attach;
        if (weaponAttach != 0) {
            const MH_STATUS weaponStatus = MH_CreateHook(reinterpret_cast<void *>(weaponAttach), reinterpret_cast<void *>(&WeaponAttachHook), reinterpret_cast<void **>(&WeaponAttach_original));
            if (weaponStatus == MH_OK) {
                MH_EnableHook(reinterpret_cast<void *>(weaponAttach));
            }
            Core::Trace("retarget: weapon attach at %p hooked: %s", reinterpret_cast<void *>(weaponAttach), weaponStatus == MH_OK ? "yes" : "no");
            const auto update = SDK::Addresses().Weapon_Update;
            if (update != 0) {
                const MH_STATUS updateStatus = MH_CreateHook(reinterpret_cast<void *>(update), reinterpret_cast<void *>(&WeaponUpdateHook), reinterpret_cast<void **>(&WeaponUpdate_original));
                if (updateStatus == MH_OK) {
                    MH_EnableHook(reinterpret_cast<void *>(update));
                }
                Core::Trace("retarget: weapon update at %p hooked: %s", reinterpret_cast<void *>(update), updateStatus == MH_OK ? "yes" : "no");
            }
            const auto owner = SDK::Addresses().Weapon_OwnerInstance;
            if (owner != 0) {
                const MH_STATUS ownerStatus = MH_CreateHook(reinterpret_cast<void *>(owner), reinterpret_cast<void *>(&WeaponOwnerInstanceHook), reinterpret_cast<void **>(&WeaponOwnerInstance_original));
                if (ownerStatus == MH_OK) {
                    MH_EnableHook(reinterpret_cast<void *>(owner));
                }
                Core::Trace("retarget: weapon owner instance at %p hooked: %s", reinterpret_cast<void *>(owner), ownerStatus == MH_OK ? "yes" : "no");
            }
            const auto setMatrix = SDK::Addresses().Entity_SetMatrix;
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
            __try {
                const uintptr_t controller = SDK::AddressOf(SDK::C_Agent::From(agent)->GetController());
                const uintptr_t physics    = controller ? SDK::At<SDK::C_AgentController>(controller)->GetPhysics() : 0;
                // Another controller kind (an NPC with an activity: the mechanic) has something else
                // there (seen: 0xB446226A): only a heap object pointer is read.
                if (!(physics > 0x10000000 && (physics & 7) == 0 && physics < 0x7FFFFFFFFFFFull)) {
                    return;
                }
                const uint32_t key = *reinterpret_cast<const uint32_t *>(physics + 0xA0);
                if (key == 0xFFFFFFFFu) {
                    return;
                }
                const uintptr_t takeOut = SDK::Addresses().Physics_TakeOut;
                for (const uintptr_t map : {physics + 0x90, physics + 0x80}) {
                    const int entry = FindPhysicsKey(map, key);
                    if (entry < 0) {
                        continue;
                    }
                    const uintptr_t list  = *reinterpret_cast<const uintptr_t *>(map) + 8 + static_cast<uint64_t>(entry) * 0x60;
                    const uintptr_t *body = *reinterpret_cast<uintptr_t *const *>(list);
                    const uint32_t bodies = *reinterpret_cast<const uint32_t *>(list + 8);
                    for (uint32_t b = 0; body && b < bodies && b < 64; ++b) {
                        SDK::Call<void(uintptr_t)>(takeOut, body[b]);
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
            __try {
                SDK::Call<void(uintptr_t, uint8_t)>(SDK::Addresses().Agent_SetVisible, agent, hidden ? 0 : 1);
            }
            __except (AVATARMP_EXCEPT) {
            }
        }

        // What hangs from the Na'vi's body (its weapon: the render component's attached children, *(rc+0x2D8))
        // shown again after the whole Na'vi was hidden: the weapon is held by the human (weaponhand).
        void ShowAttached(uintptr_t agent) {
            __try {
                const uintptr_t holder = SDK::AddressOf(SDK::C_Agent::From(agent)->GetRenderHolder());
                const uintptr_t rc     = holder ? SDK::At<SDK::C_RenderHolder>(holder)->GetRenderComponent() : 0;
                const uintptr_t list   = rc ? *reinterpret_cast<const uintptr_t *>(rc + 0x2D8) : 0;
                if (!list || *reinterpret_cast<const int *>(list + 0x3C) == 3) {
                    return;
                }
                const uintptr_t show = SDK::Addresses().RenderNode_Show;
                uintptr_t child = *reinterpret_cast<const uintptr_t *>(list + 0x30);
                for (int i = 0; child && i < 32; ++i) {
                    SDK::Call<void(uintptr_t, uint8_t, uint8_t)>(show, child, 1, 0);
                    child = *reinterpret_cast<const uintptr_t *>(child + 0x18);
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
                std::memcpy(entity, &SDK::C_Agent::From(agent)->GetMatrix(), sizeof(entity));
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
                const uintptr_t x    = SDK::AddressOf(SDK::C_Agent::From(agent)->GetCharacterState());
                const uintptr_t set  = x ? SDK::At<SDK::C_CharacterState>(x)->GetAnimationManager() : 0;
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
                std::memcpy(position, &SDK::C_Agent::From(agent)->GetPosition(), 12);
                *heading = SDK::C_Agent::From(agent)->GetHeading();
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The Na'vi's place for the human, from the snapshots (gPoseBuffer): before its update, the one
        // after the place it was last given (chosen); after its update, the same again. False: read live.
        bool BufferedSourcePlace(float at[3], float *heading, bool choose) {
            if (!gPoseBuffer.load(std::memory_order_relaxed) || gEvalSourceAgent.load(std::memory_order_relaxed) != gFollowSource.load(std::memory_order_relaxed)) {
                return false;
            }
            std::lock_guard evalLock(gEvalMutex);
            const uint64_t latest = gSourceSnapshotSeq;
            if (latest < 2) {
                return false;
            }
            if (choose || !gHumanPlaceValid) {
                const uint64_t chosen = (gPlacedSeq != 0 && latest >= gPlacedSeq + 2) ? latest - 1 : latest;
                const float *place    = chosen == latest ? gSourcePlace : gSourcePlacePrev;
                const float face      = chosen == latest ? gSourceSnapshotHeading : gSourceSnapshotPrevHeading;
                if (gPlacedSeq != 0) {
                    if (chosen == gPlacedSeq) {
                        ++gPlaceRepeated;
                    }
                    else {
                        ++gPlaceNew;
                        gPlaceSkipped += chosen > gPlacedSeq + 1 ? static_cast<uint32_t>(chosen - gPlacedSeq - 1) : 0;
                    }
                }
                gPlacedSeq = chosen;
                std::memcpy(gHumanPlace, place, 12);
                gHumanPlace[3]   = face;
                gHumanPlaceValid = true;
            }
            std::memcpy(at, gHumanPlace, 12);
            *heading = gHumanPlace[3];
            return true;
        }
    } // namespace

    bool RetargetFollowing() {
        return gFollowTarget.load(std::memory_order_relaxed) != 0;
    }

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

    void SetFormFollow(uintptr_t replica, uintptr_t source, uintptr_t serverTarget) {
        if (!replica || !source || !serverTarget) {
            SetRetargetFollow(0, 0);
            SetRetargetTest(0, 0, 0.72f);
            gFormFollow = false;
            return;
        }
        // No bone retarget: what an earlier human left is taken down first (it also clears the follow's agents).
        SetRetargetTest(0, 0, 0.72f);
        {
            std::lock_guard lock(gMutex);
            gTargetForFollow = replica;
            gSourceForFollow = source;
        }
        gWeaponOnHuman = false; // nothing of the Na'vi's is drawn on a form
        gFormFollow    = true;
        SetRetargetFollow(serverTarget, 0);
    }

    void SetFormFollowLift(float metres) {
        gFormLift = metres;
    }

    uintptr_t NpcVariableAddress(uintptr_t agent, const char *name) {
        return agent && name ? NpcVariable(agent, name) : 0;
    }

    bool FormFollowing() {
        return gFormFollow.load() && gFollowTarget.load() != 0;
    }

    void DisableFollowerPhantoms(uintptr_t agent) {
        if (agent) {
            DisablePhantoms(agent);
        }
    }

    void RetargetServerTick() {
        // The game rebuilt the Na'vi's (or the human's) body after the retarget was set up, with a new
        // animation instance: the human kept copying the dead one (on joining, the Na'vi's look lands
        // ~3 s after the human: legs blades, jerky moves, the weapon off its hand, until /character).
        // Set up again on the new instances, as /character does.
        {
            static ULONGLONG checkedAt = 0;
            const ULONGLONG now        = GetTickCount64();
            if (now - checkedAt > 250 && gFollowTarget.load() && !gFormFollow.load()) {
                checkedAt = now;
                uintptr_t target = 0, source = 0;
                {
                    std::lock_guard lock(gMutex);
                    target = gTargetForFollow;
                    source = gSourceForFollow;
                }
                const uintptr_t sourceNow = source ? InstanceOf(source) : 0, targetNow = target ? InstanceOf(target) : 0;
                const uintptr_t sourceWas = gSourceInstance.load(), targetWas = gTargetInstance.load();
                if (sourceNow && targetNow && sourceWas && targetWas && (sourceNow != sourceWas || targetNow != targetWas)) {
                    Core::Trace("retarget: animation instances replaced by the game (source %p -> %p, target %p -> %p): set up again", reinterpret_cast<void *>(sourceWas),
                        reinterpret_cast<void *>(sourceNow), reinterpret_cast<void *>(targetWas), reinterpret_cast<void *>(targetNow));
                    SetRetargetTest(target, source, gScale);
                }
            }
        }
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
                const auto target = SDK::Addresses().Simulation_Update;
                const bool ok = target && MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<void *>(&SimUpdateHook), reinterpret_cast<void **>(&SimUpdate_original)) == MH_OK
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
        int n = 0;
        __try {
            const uintptr_t holder = SDK::AddressOf(SDK::C_Agent::From(agent)->GetRenderHolder());
            const uintptr_t rc     = holder ? SDK::At<SDK::C_RenderHolder>(holder)->GetRenderComponent() : 0;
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
                    SDK::Call<void(uintptr_t, uint8_t, uint8_t)>(SDK::Addresses().RenderNode_Show, child, static_cast<uint8_t>(show), 0);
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
        const float sectorScale = *reinterpret_cast<const float *>(SDK::Addresses().SectorScale);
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

    float DrawnHeight(uintptr_t agent) {
        if (!agent) {
            return 0.0f;
        }
        const float sectorScale = *reinterpret_cast<const float *>(SDK::Addresses().SectorScale);
        Bones bones {};
        if (!ReadBones(agent, bones, sectorScale)) {
            return 0.0f;
        }
        float low = 0.0f, high = 0.0f;
        __try {
            for (int b = 0; b < bones.count; ++b) {
                const float y = bones.matrices[b * 16 + 13];
                if (!std::isfinite(y)) {
                    continue;
                }
                low  = b == 0 ? y : std::min(low, y);
                high = b == 0 ? y : std::max(high, y);
            }
        }
        __except (AVATARMP_EXCEPT) {
            return 0.0f;
        }
        return high - low; // the sector offset is common to all bones
    }

    namespace {
        // The agent's local bone rotations as its animation instance evaluated them (4 floats a bone; the
        // drawn matrices of a client NPC do not show its gait: 2026-12-12, 0 while a hexapede walked).
        int RelativeBones(uintptr_t agent, float *out, int max) {
            const uintptr_t instance = InstanceOf(agent);
            float *data    = nullptr;
            uint32_t count = 0;
            if (!instance || !RotationsOf(instance, &data, &count)) {
                return 0;
            }
            __try {
                const int n = std::min(static_cast<int>(count) * 4, max * 3);
                std::memcpy(out, data, sizeof(float) * n);
                return n / 3;
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }
    } // namespace

    float DrawnPoseChange(uintptr_t agent) {
        // Against the last call's: how much its local rotations changed (quaternion components, a mean over
        // groups of three floats). A gait turns the legs' joints every frame; an idle barely.
        constexpr int kMax = 1024;
        static float last[kMax * 3], now[kMax * 3];
        static uintptr_t lastAgent = 0;
        static int lastCount       = 0;
        const int count = agent ? RelativeBones(agent, now, kMax) : 0;
        if (!count) {
            lastAgent = 0;
            return -1.0f;
        }
        float moved = -1.0f;
        if (agent == lastAgent && count == lastCount) {
            int n = 0;
            moved = 0.0f;
            for (int i = 0; i < count * 3; i += 3) {
                const float dx = now[i] - last[i], dy = now[i + 1] - last[i + 1], dz = now[i + 2] - last[i + 2];
                const float d  = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (std::isfinite(d) && d < 5.0f) {
                    moved += d;
                    ++n;
                }
            }
            moved = n ? moved / static_cast<float>(n) : 0.0f;
        }
        std::memcpy(last, now, sizeof(float) * 3 * count);
        lastAgent = agent;
        lastCount = count;
        return moved;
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
        else if (std::strcmp(name, "posebuffer") == 0) {
            gPoseBuffer = on;
        }
        else if (std::strcmp(name, "driveflags") == 0) {
            gClearDriveFlags = on;
        }
        else if (std::strcmp(name, "humanplaced") == 0) {
            SetHumanPlaced(on);
        }
        else if (std::strncmp(name, "camspin", 7) == 0) {
            SetCameraSpin(on ? static_cast<float>(std::atof(name + 7)) : 0.0f);
        }
        else if (std::strncmp(name, "camlag", 6) == 0) {
            SetCameraLag(on ? std::atoi(name + 6) : 0);
        }
        else if (std::strcmp(name, "formpilot") == 0) {
            gFormPilot = on;
        }
        else if (std::strcmp(name, "formheading") == 0) {
            gFormOwnHeading = on;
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
        if (target) {
            gFormFollow = false; // a bone retarget again: the human's path
        }
        std::lock_guard lock(gMutex);
        gScale = scale > 0.05f && scale < 5.0f ? scale : 0.72f;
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
            gWeaponChestSource = source ? BoneIndex(source, "C_spine_04") : -1;
            gWeaponChestTarget = target ? BoneIndex(target, "C_spine_04") : -1;
            gWeaponHasLast     = false;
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
            gEvalSourceRoot             = gPairs.empty() ? -1 : gPairs.front().source; // the root marker
            gSourceTranslations.clear();
            gEvalApplied = 0;
        }
        gTargetForFollow = target;
        gSourceForFollow = source;
        Core::Trace("retarget: test %s (target %p, source %p, scale %.2f)", target ? "on" : "off", reinterpret_cast<void *>(target), reinterpret_cast<void *>(source), gScale);
    }

    namespace {
        // The human's character state as its client controller holds it (*(controller+0x580)).
        SDK::C_CharacterState *HumanCharState(uintptr_t agent) {
            SDK::C_CharacterState *state = nullptr;
            SDK::Try([&] {
                if (SDK::C_AgentController *controller = SDK::C_Agent::From(agent)->GetController()) {
                    state = controller->GetCharState();
                }
            });
            return state;
        }

        void GuardRootMotion(uintptr_t agent) {
            SDK::C_CharacterState *state = HumanCharState(agent);
            if (!state) {
                return;
            }
            bool driving = false;
            SDK::Try([&] {
                driving = state->DrivesRootMotion();
                if (driving && gClearDriveFlags.load(std::memory_order_relaxed)) {
                    state->ClearRootMotionDrive();
                }
            });
            ++gDriveCheckedFrames;
            if (driving) {
                ++gDriveFlagFrames;
            }
            // The human updates on a different worker thread every frame: one of them traces.
            static std::atomic<ULONGLONG> tracedAt {0};
            const ULONGLONG now = GetTickCount64();
            ULONGLONG was       = tracedAt.load();
            if (now - was >= 5000 && tracedAt.compare_exchange_strong(was, now)) {
                const uint32_t frames = gDriveCheckedFrames.exchange(0), set = gDriveFlagFrames.exchange(0);
                bool same = false;
                SDK::Try([&] { same = SDK::C_Agent::From(agent)->GetCharacterState() == state; });
                Core::Trace("human: root-motion drive set in %u of %u frames in 5 s (%s; controller state %s the agent's)", set, frames,
                    gClearDriveFlags.load() ? "cleared" : "left", same ? "is" : "is NOT");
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
        if (agent == gFollowTarget.load() && !gSideBySide.load() && !(gFormFollow.load(std::memory_order_relaxed) && gFormPilot.load(std::memory_order_relaxed))) {
            float at[3] {}, heading = 0.0f;
            if (BufferedSourcePlace(at, &heading, true) || ReadPlace(gFollowSource.load(), at, &heading)) {
                if (gFormFollow.load(std::memory_order_relaxed)) {
                    at[1] += gFormLift.load(std::memory_order_relaxed);
                    if (gFormOwnHeading.load(std::memory_order_relaxed)) {
                        float place[3] {};
                        ReadPlace(agent, place, &heading);
                    }
                }
                PlaceEntity(agent, at, heading + gYawOffset.load());
                if (gHoldAim.load() && !gFormFollow.load(std::memory_order_relaxed)) {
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
                // Whole Na'vi hidden, what hangs from it too: hiding the body alone (for the weapon) left its
                // braid and tail drawn about the human (dark shapes on its legs and shoulder, by camera
                // angle), and did not show the weapon anyway.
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
        if (agent == gFollowTarget.load() && !gFormFollow.load(std::memory_order_relaxed)) {
            GuardRootMotion(agent);
        }
        if (agent == gEvalTargetAgent.load(std::memory_order_relaxed) || agent == gEvalSourceAgent.load(std::memory_order_relaxed)) {
            std::lock_guard evalLock(gEvalMutex);
            if (agent && agent == gEvalTargetAgent) {
                CopyDrawn(agent, gTargetSnapshot);
            }
            if (agent && agent == gEvalSourceAgent) {
                std::swap(gSourceSnapshotPrev, gSourceSnapshot);
                gSourceSnapshotPrevHeading = gSourceSnapshotHeading;
                std::memcpy(gSourcePlacePrev, gSourcePlace, sizeof(gSourcePlace));
                CopyDrawn(agent, gSourceSnapshot);
                ++gSourceSnapshotSeq;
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
                    // Feet in the world, the human's (the target bones mapped onto the Na'vi's feet) and the Na'vi's: a
                    // foot that moves while the body stands is a slide.
                    float feet[8] {};
                    for (int f = 0; f < 2; ++f) {
                        const int sf = gEvalSourceFeet[f];
                        if (sf >= 0 && static_cast<size_t>(sf) < n) {
                            feet[4 + f * 2]     = gSourceSnapshot[sf * 16 + 12];
                            feet[4 + f * 2 + 1] = gSourceSnapshot[sf * 16 + 14];
                        }
                        for (size_t tb = 0; sf >= 0 && tb < gEvalTargetToSource.size() && tb < hn; ++tb) {
                            if (gEvalTargetToSource[tb] == sf) {
                                feet[f * 2]     = gTargetSnapshot[tb * 16 + 12];
                                feet[f * 2 + 1] = gTargetSnapshot[tb * 16 + 14];
                                break;
                            }
                        }
                    }
                    Core::Trace("steps: entity %.3f %.3f %.3f | drawn marker y %.3f pelvis y %.3f low foot y %.3f | human entity %.3f %.3f %.3f drawn pelvis y %.3f | feet human %.3f %.3f %.3f %.3f navi %.3f %.3f %.3f %.3f",
                        place[0], place[1], place[2], markerY, pelvisY, footY, human[0], human[1], human[2], hPelvis, feet[0], feet[1], feet[2], feet[3], feet[4], feet[5], feet[6], feet[7]);
                }
                ProbeWeaponHand(agent, gSourceInstance);
                ReadPlace(agent, gSourcePlace, &gSourceSnapshotHeading);
                // (Moving its weapon bones' drawn matrices onto the human did not move its weapon, 2026-11-28:
                // the weapon is not drawn from them.)
            }
        }
        // The human's replica on the Na'vi's place, every frame (after its own update, before drawing).
        if (agent == gFollowTarget.load()) {
            float at[3] {}, heading = 0.0f;
            if (!(gFormFollow.load(std::memory_order_relaxed) && gFormPilot.load(std::memory_order_relaxed)) &&
                ((!gSideBySide.load() && BufferedSourcePlace(at, &heading, false)) || ReadPlace(gFollowSource.load(), at, &heading))) {
                if (gSideBySide.load()) {
                    // 1.5 m to the source's right, to see both poses together.
                    at[0] += 1.5f * std::cos(heading);
                    at[2] -= 1.5f * std::sin(heading);
                }
                if (gFormFollow.load(std::memory_order_relaxed)) {
                    at[1] += gFormLift.load(std::memory_order_relaxed);
                    if (gFormOwnHeading.load(std::memory_order_relaxed)) {
                        float place[3] {};
                        ReadPlace(agent, place, &heading);
                    }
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

    namespace {
        bool BoneWorldRows(uintptr_t agent, uintptr_t instance, int bone, float *world) {
            __try {
                alignas(16) float model[16] {}, root[16] {};
                if (instance) {
                    SDK::Call<void *(uintptr_t, float *)>(SDK::Addresses().AnimInstance_World, instance, root);
                }
                else {
                    std::memcpy(root, &SDK::C_Agent::From(agent)->GetMatrix(), sizeof(root)); // the entity's matrix
                }
                if (bone >= 0 && instance && BoneModelRows(instance, bone, model)) {
                    MatMul(model, root, world);
                }
                else {
                    std::memcpy(world, root, sizeof(root));
                }
                for (int k = 0; k < 16; ++k) {
                    if (!std::isfinite(world[k])) {
                        return false;
                    }
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    bool AgentBoneWorld(uintptr_t agent, const char *bone, float world[16]) {
        if (!agent) {
            return false;
        }
        // Our Na'vi hidden under a human we play: the human is what is seen.
        if (agent == gFollowSource.load() && gFollowTarget.load()) {
            agent = gFollowTarget.load();
        }
        const uintptr_t instance = InstanceOf(agent);
        const int index          = bone && bone[0] && instance ? BoneIndex(agent, bone) : -1;
        return BoneWorldRows(agent, instance, index, world);
    }
} // namespace AvatarMP::Game
