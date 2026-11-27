#include <utils/safe_win32.h>

#include "retarget.h"

#include "core/crash.h"
#include "core/trace.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        // docs/re/play_as_human.md 11.
        constexpr uintptr_t kCharState     = 0x1A8; // agent -> char state
        constexpr uintptr_t kPose          = 0x4F8; // char state -> bone matrices
        constexpr uintptr_t kHolder        = 0x850; // agent: embedded object, vf0 -> skeleton holder
        constexpr uintptr_t kSkeletonOfRva = 0x2D5E740; // (holder, 0) -> skeleton resource
        constexpr uintptr_t kSectorScaleRva = 0x60C1C8C; // float: a sector unit in metres

        struct Pair {
            int source;
            int target;
        };

        std::mutex gMutex;
        uintptr_t gTarget = 0, gSource = 0;
        float gScale      = 0.72f;
        std::vector<Pair> gPairs; // shared bones, by index in each skeleton
        int gSourcePelvis = -1, gTargetPelvis = -1;
        uint32_t gFrames  = 0;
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

        // A bone's index by name, the game's own lookup (0x143DF0520 on the agent's pose), or -1.
        int BoneIndex(uintptr_t agent, const char *name) {
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            __try {
                const uintptr_t state = *reinterpret_cast<const uintptr_t *>(agent + kCharState);
                const uintptr_t pose  = state ? *reinterpret_cast<const uintptr_t *>(state + kPose) : 0;
                return pose ? reinterpret_cast<int(__fastcall *)(uintptr_t, const char *)>(base + 0x3DF0520)(pose, name) : -1;
            }
            __except (AVATARMP_EXCEPT) {
                return -1;
            }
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
            gSourcePelvis = BoneIndex(source, "C_pelvis");
            gTargetPelvis = BoneIndex(target, "C_pelvis");
            Core::Trace("retarget: %zu shared bones of %zu (source) and %zu (target); pelvis %d -> %d", gPairs.size(), sourceMap.size(), targetMap.size(), gSourcePelvis, gTargetPelvis);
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

    namespace {
        std::atomic<uintptr_t> gGuardPage {0};
        std::atomic<int> gGuardLeft {0};
        PVOID gGuardHandler = nullptr;

        LONG CALLBACK GuardHandler(EXCEPTION_POINTERS *info) {
            if (info->ExceptionRecord->ExceptionCode != STATUS_GUARD_PAGE_VIOLATION) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
            const uintptr_t page    = gGuardPage.load();
            const uintptr_t address = info->ExceptionRecord->ExceptionInformation[1];
            if (!page || address < page || address >= page + 0x1000) {
                return EXCEPTION_CONTINUE_SEARCH;
            }
            const bool write   = info->ExceptionRecord->ExceptionInformation[0] == 1;
            static std::atomic<int> reads {0};
            if (!write && reads.fetch_add(1) >= 12) {
                return EXCEPTION_CONTINUE_EXECUTION; // readers: the first dozen traced only
            }
            const uintptr_t rip = info->ContextRecord->Rip;
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const uintptr_t ret  = *reinterpret_cast<const uintptr_t *>(info->ContextRecord->Rsp);
            Core::Trace("pose probe: %s of %p at %p (afop+%llx), thread %lu, [rsp] %p", write ? "WRITE" : "read", reinterpret_cast<void *>(address), reinterpret_cast<void *>(rip),
                static_cast<unsigned long long>(rip - base), GetCurrentThreadId(), reinterpret_cast<void *>(ret));
            // The guard went with this access: armed again for the next writes (single step would be
            // needed to re-arm after the instruction; re-armed from the next frame instead).
            if (write && gGuardLeft.fetch_sub(1) <= 1) {
                gGuardPage = 0;
            }
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    } // namespace

    void ProbePoseWriter(uintptr_t agent, int writes) {
        Bones bones {};
        const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        if (!ReadBones(agent, bones, *reinterpret_cast<const float *>(base + kSectorScaleRva))) {
            Core::Trace("pose probe: no bones for %p", reinterpret_cast<void *>(agent));
            return;
        }
        if (!gGuardHandler) {
            gGuardHandler = AddVectoredExceptionHandler(1, &GuardHandler);
        }
        const uintptr_t page = reinterpret_cast<uintptr_t>(bones.matrices) & ~static_cast<uintptr_t>(0xFFF);
        gGuardLeft           = writes;
        gGuardPage           = page;
        DWORD old            = 0;
        const BOOL ok        = VirtualProtect(reinterpret_cast<void *>(page), 0x1000, PAGE_READWRITE | PAGE_GUARD, &old);
        Core::Trace("pose probe: page %p of %p's matrices %p guarded: %s", reinterpret_cast<void *>(page), reinterpret_cast<void *>(agent), static_cast<void *>(bones.matrices), ok ? "yes" : "NO");
    }

    void RearmPoseProbe() {
        const uintptr_t page = gGuardPage.load();
        if (page && gGuardLeft.load() > 0) {
            DWORD old = 0;
            VirtualProtect(reinterpret_cast<void *>(page), 0x1000, PAGE_READWRITE | PAGE_GUARD, &old);
        }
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
        RearmPoseProbe();
        std::lock_guard lock(gMutex);
        if (agent != gTarget || gPairs.size() < 20 || !gHasWritten) {
            return;
        }
        float now[16];
        if (CopyBone(agent, gPairs[19].target, now)) {
            (std::memcmp(now, gWritten, sizeof(now)) == 0 ? gKept : gChanged)++;
            std::memcpy(gBeforeUpdate, now, sizeof(now));
        }
    }

    void RetargetAfterUpdate(uintptr_t agent) {
        if (!agent) {
            return;
        }
        std::lock_guard lock(gMutex);
        if (agent != gTarget || !gSource || gPairs.empty()) {
            return;
        }
        float updated[16];
        if (gHasWritten && gPairs.size() >= 20 && CopyBone(agent, gPairs[19].target, updated) && std::memcmp(updated, gBeforeUpdate, sizeof(updated)) != 0) {
            ++gChangedByUpdate; // the game's update itself wrote the pose
        }
        Apply(gTarget, gSource, gScale);
        gHasWritten = gPairs.size() >= 20 && CopyBone(agent, gPairs[19].target, gWritten);
        if (gFrames == 0) {
            Core::Trace("retarget: probe bone %d (source %d): copied %d", gPairs.size() >= 20 ? gPairs[19].target : -1, gPairs.size() >= 20 ? gPairs[19].source : -1, gHasWritten);
        }
        if (++gFrames == 1 || gFrames % 300 == 0) {
            Core::Trace("retarget: %u frames applied; before the next update our bone was kept %u, changed %u times; the update itself wrote it %u times", gFrames, gKept, gChanged,
                gChangedByUpdate);
        }
    }
} // namespace AvatarMP::Game
