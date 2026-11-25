#include <utils/safe_win32.h>

#include "mounts.h"

#include "native_mount.h"
#include "core/checks.h"
#include "core/test_switches.h"
#include "anim_records.h"
#include "patterns.h"
#include "server_world.h"
#include "player_clone.h"
#include "toggles.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <intrin.h>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;

        // Build-specific (docs/re/mounts.md section 8).
        constexpr uintptr_t kNpcVarsVtableRva = 0x633CB88;
        constexpr size_t kNpcVarsSize         = 0x2B90;
        constexpr size_t kMaxRecords          = 1024;
        constexpr float kParking[3]           = {0.0f, -2000.0f, 0.0f};

        using SpawnMount_t     = void(__fastcall *)(uintptr_t, const float *, float, const int *, uint8_t);
        using MountUp_t        = void(__fastcall *)(uintptr_t, uintptr_t, const int *);
        using Dismount_t       = void(__fastcall *)(uintptr_t);
        using CancelOrder_t    = void(__fastcall *)(uintptr_t, uint32_t);
        using SetRotation_t    = void(__fastcall *)(uintptr_t, const float *);
        using SetMountState_t  = void(__fastcall *)(uintptr_t, const uint64_t *, const int *, const int *);
        SetMountState_t gSetMountState = nullptr;
        using BansheeCall_t            = void(__fastcall *)(uintptr_t, const float *, const float *);
        BansheeCall_t gBansheeCall     = nullptr;
        SpawnMount_t gSpawnMount   = nullptr;
        MountUp_t gMountUp         = nullptr;
        Dismount_t gDismount       = nullptr;
        CancelOrder_t gCancelOrder = nullptr;
        SetRotation_t gSetRotation = nullptr;
        bool gUsable               = false;

        // --- Animation variables of the mount (an NPC variable object) ---
        struct Record {
            uint32_t value, size;
        };
        Record gRecords[kMaxRecords];
        size_t gRecordCount = 0;
        std::atomic_bool gRecordsKnown {false};

        // The local player's riding, read on the client.
        std::mutex gLocalMutex;
        Mount gLocal;
        std::atomic<uintptr_t> gLocalMountAgent {0};
        std::atomic<uintptr_t> gLocalRiderAgent {0}; // our agent while it rides (0 otherwise)
        uint8_t gLocalBlock[kNpcVarsSize];
        bool gLocalKnown = false;
        uint8_t gSentBlock[kNpcVarsSize];
        bool gSentAny = false;

        // Remote players' mounts: animation as received (applied 100 ms late, as the rider's), and
        // the client replica of each (by its entity GUID).
        struct Remote {
            std::deque<std::pair<ULONGLONG, std::string>> pending;
            uint8_t block[kNpcVarsSize] {};
            bool known[kMaxRecords] {};
        };
        std::mutex gRemoteMutex;
        std::unordered_map<uint64_t, std::unique_ptr<Remote>> gRemote;
        struct Shown {
            uint64_t guid[2];
            uint64_t playerId;
            Mount mount;
            bool linked = false; // its rider seated by the game: placed by the game too
        };
        std::vector<Shown> gShown; // under gRemoteMutex: the fallback's puppets
        // Mounts of riders seated the native way (the mount adapter): animated here, never placed.
        struct NativeShown {
            uint64_t guid[2];
            uint64_t playerId;
            int type;
        };
        std::vector<NativeShown> gNativeShown; // under gRemoteMutex
        std::atomic_bool gAnyShown {false};

        void UpdateAnyShown() {
            gAnyShown = !gShown.empty() || !gNativeShown.empty();
        }

        bool ReadQword(uintptr_t address, uint64_t *out) {
            __try {
                *out = *reinterpret_cast<const uint64_t *>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadName(uintptr_t record) {
            __try {
                const char *text   = reinterpret_cast<const char *>(record + 0x08);
                const uint8_t flag = *reinterpret_cast<const uint8_t *>(record + 0x17);
                if (flag > 1) {
                    return false;
                }
                if (flag == 1) {
                    text = *reinterpret_cast<const char *const *>(record + 0x08);
                }
                size_t i = 0;
                for (; i < 96 && text[i]; ++i) {
                    if (text[i] < 0x20 || text[i] > 0x7E) {
                        return false;
                    }
                }
                return i >= 2 && i < 96;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void FindRecords(uintptr_t vars) {
            uint32_t starts[kMaxRecords];
            size_t count = 0;
            for (uintptr_t offset = 0x08; offset + 0x20 <= kNpcVarsSize && count < kMaxRecords; offset += 8) {
                uint64_t vtable = 0;
                if (!ReadQword(vars + offset, &vtable) || vtable < gBase + 0x5000000 || vtable >= gBase + 0x7000000 || !ReadName(vars + offset)) {
                    continue;
                }
                starts[count++] = static_cast<uint32_t>(offset);
                offset += 0x18;
            }
            // A span ends at the next record, found or not: every record starts with its vtable. Records
            // of another layout (transform/IK, vtable 0x14633C948, their name at +0x10) are not found
            // by the name check, and were copied whole inside the span before them, their name
            // strings' heap pointers from the sender's game included: the next graph rebind (an
            // equip) wrote through them and crashed, or the replica's destruction freed them
            // (docs/re/crash_animvars_after_equip.md, 2026-11-21).
            for (size_t i = 0; i < count; ++i) {
                const uint32_t value = starts[i] + 0x1C;
                uint32_t end         = i + 1 < count ? starts[i + 1] : static_cast<uint32_t>(kNpcVarsSize);
                for (uint32_t at = (value + 7) & ~7u; at + 8 <= end; at += 8) {
                    uint64_t qword = 0;
                    if (ReadQword(vars + at, &qword) && qword >= gBase + 0x5000000 && qword < gBase + 0x7000000) {
                        end = at;
                        break;
                    }
                }
                gRecords[i] = {value, end > value ? end - value : 0};
            }
            // Record types holding a pointer into this game's heap never cross (anim_records.h): every
            // record of a type found with one is left out, whatever its value is now.
            uint64_t pointerTypes[16];
            size_t pointerTypeCount = 0;
            for (size_t i = 0; i < count; ++i) {
                uint64_t vtable = 0;
                if (gRecords[i].size && ReadQword(vars + starts[i], &vtable) && pointerTypeCount < 16
                    && AnimRecords::SpanHoldsPointer(reinterpret_cast<const uint8_t *>(vars), gRecords[i].value, gRecords[i].size)
                    && std::find(pointerTypes, pointerTypes + pointerTypeCount, vtable) == pointerTypes + pointerTypeCount) {
                    pointerTypes[pointerTypeCount++] = vtable;
                }
            }
            size_t left = 0;
            for (size_t i = 0; i < count; ++i) {
                uint64_t vtable = 0;
                if (gRecords[i].size && ReadQword(vars + starts[i], &vtable) && std::find(pointerTypes, pointerTypes + pointerTypeCount, vtable) != pointerTypes + pointerTypeCount) {
                    Core::Trace("%s: record %zu (+0x%x, %u bytes, type +0x%llx) holds a pointer: left out", "mount", i, starts[i], gRecords[i].size, static_cast<unsigned long long>(vtable - gBase));
                    gRecords[i].size = 0;
                    ++left;
                }
            }
            if (left) {
                Core::Trace("%s: %zu records of %zu pointer-holding types left out", "mount", left, pointerTypeCount);
            }
            gRecordCount = count;
            Core::Trace("mount: %zu animation variable records", count);
        }

        uintptr_t NpcVars(uintptr_t self) {
            __try {
                const uintptr_t set  = *reinterpret_cast<const uintptr_t *>(self + 0x590);
                const uintptr_t vars = set ? *reinterpret_cast<const uintptr_t *>(set + 0x08) : 0;
                return vars && *reinterpret_cast<const uintptr_t *>(vars) == gBase + kNpcVarsVtableRva ? vars : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool CopyBlock(uintptr_t vars, uint8_t *block, const bool *only, bool read) {
            __try {
                for (size_t i = 0; i < gRecordCount; ++i) {
                    if (only && !only[i]) {
                        continue;
                    }
                    const Record &r = gRecords[i];
                    if (read) {
                        std::memcpy(block + r.value, reinterpret_cast<const void *>(vars + r.value), r.size);
                    }
                    else {
                        AnimRecords::WriteValue(reinterpret_cast<uint8_t *>(vars), block, r.value, r.size);
                    }
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The rider's mounting component: whether it rides, the kind, and the mount (client agent).
        bool ReadRiding(uintptr_t agent, Mount *mount, uintptr_t *mountAgent) {
            __try {
                const uintptr_t mc = *reinterpret_cast<const uintptr_t *>(agent + 0x278);
                if (!mc) {
                    return false;
                }
                const uint64_t g0  = *reinterpret_cast<const uint64_t *>(mc + 0x18);
                const uint64_t g1  = *reinterpret_cast<const uint64_t *>(mc + 0x20);
                const int ownType  = *reinterpret_cast<const int *>(mc + 0x34);
                const uintptr_t h  = *reinterpret_cast<const uintptr_t *>(mc + 0x28);
                mount->mounted     = (g0 || g1) && ownType == -1 ? 1 : 0;
                mount->type        = static_cast<uint8_t>(*reinterpret_cast<const int *>(mc + 0x30) & 0xFF);
                *mountAgent        = mount->mounted && h ? *reinterpret_cast<const uintptr_t *>(h + 0x28) : 0;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The riding state's mount part: rs = *(*(agent+0x1A8) + 0x50) on the ground (0x48 in the
        // air), bytes +0x80..+0xCF.
        bool ReadRidingState(uintptr_t agent, int type, float *out) {
            __try {
                const uintptr_t cs = *reinterpret_cast<const uintptr_t *>(agent + 0x1A8);
                const uintptr_t rs = cs ? *reinterpret_cast<const uintptr_t *>(cs + (type == 0 ? 0x48 : 0x50)) : 0;
                if (!rs) {
                    return false;
                }
                std::memcpy(out, reinterpret_cast<const void *>(rs + 0x80), 0x50);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool WriteRidingState(uintptr_t agent, int type, const float *in) {
            __try {
                const uintptr_t cs = *reinterpret_cast<const uintptr_t *>(agent + 0x1A8);
                const uintptr_t rs = cs ? *reinterpret_cast<const uintptr_t *>(cs + (type == 0 ? 0x48 : 0x50)) : 0;
                if (!rs) {
                    return false;
                }
                std::memcpy(reinterpret_cast<void *>(rs + 0x80), in, 0x50);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadPose(uintptr_t agent, float *position, float *euler) {
            __try {
                std::memcpy(position, reinterpret_cast<const void *>(agent + 0x94), sizeof(float) * 3);
                std::memcpy(euler, reinterpret_cast<const void *>(agent + 0xA0), sizeof(float) * 3);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadGuid(uintptr_t agent, uint64_t *guid) {
            __try {
                const uintptr_t id = *reinterpret_cast<const uintptr_t *>(agent + 0x28);
                if (!id) {
                    return false;
                }
                guid[0] = *reinterpret_cast<const uint64_t *>(id + 0x18);
                guid[1] = *reinterpret_cast<const uint64_t *>(id + 0x20);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool Rotate(uintptr_t agent, const float *euler) {
            __try {
                gSetRotation(agent, euler);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void Decode(Remote &remote, const std::string &data) {
            if (data.size() < 6) {
                return;
            }
            const auto *p   = reinterpret_cast<const uint8_t *>(data.data());
            const auto *end = p + data.size();
            uint16_t count  = 0;
            std::memcpy(&count, p + 4, 2);
            p += 6;
            for (uint16_t i = 0; i < count && p + 4 <= end; ++i) {
                uint16_t index = 0, size = 0;
                std::memcpy(&index, p, 2);
                std::memcpy(&size, p + 2, 2);
                p += 4;
                if (p + size > end) {
                    return;
                }
                if (index < gRecordCount && gRecords[index].size == size) {
                    std::memcpy(remote.block + gRecords[index].value, p, size);
                    remote.known[index] = true;
                }
                p += size;
            }
        }

        // --- Server side: the characters' mounts ---
        struct Ridden {
            uint64_t playerId = 0;
            uintptr_t rider   = 0;
            uintptr_t mount   = 0; // server agent
            uintptr_t record  = 0; // its spawn record
            uint8_t type      = 0;
            ULONGLONG placedAt = 0;
            ULONGLONG spawnedAt = 0;
        };
        std::vector<Ridden> gRidden; // server thread only

        uintptr_t SpawnFor(uintptr_t rider, const Mount &state, bool cancelOrder = true) {
            Core::Crumb("mount spawn", rider, static_cast<uintptr_t>(state.type));
            __try {
                const uintptr_t mc = *reinterpret_cast<const uintptr_t *>(rider + 0x278);
                if (!mc || !*reinterpret_cast<const uintptr_t *>(mc + 0x210)) {
                    return 0;
                }
                const int type = state.type;
                gSpawnMount(mc, state.position, state.euler[0], &type, 0);
                const uintptr_t slot   = mc + 0x238 + static_cast<uintptr_t>(type) * 0x50;
                const uintptr_t handle = *reinterpret_cast<const uintptr_t *>(slot + 0x10);
                const uintptr_t record = handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
                const uintptr_t entity = record ? *reinterpret_cast<const uintptr_t *>(record + 0x08) : 0;
                const uintptr_t mount  = entity ? *reinterpret_cast<const uintptr_t *>(entity + 0x28) : 0;
                const uint32_t order   = *reinterpret_cast<const uint32_t *>(slot + 0x30);
                if (cancelOrder && record && order) {
                    gCancelOrder(record, order);
                    *reinterpret_cast<uint32_t *>(slot + 0x30) = 0;
                }
                return mount;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // Mount-up kinds: 0 instant (works for the direhorse); the ikran was left alone with it, 3
        // is a direct mount-up of the order-completion path (docs/re/mounts.md section 2.4).
        bool Link(uintptr_t rider, uintptr_t mount, int type) {
            Core::Crumb("mount up", rider, mount);
            __try {
                const int up = 0; // (3 for the ikran kept the local player from flying, mounts_v3.md B)
                gMountUp(rider, mount, &up);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The bare link (docs/re/mounts.md section 2.1): each side's mounting component names the
        // other, replicated to the clients; nothing else (no stats, no mount events).
        bool BareLink(uintptr_t rider, uintptr_t mount, int type, bool link) {
            Core::Crumb(link ? "mount bare link" : "mount bare unlink", rider, mount);
            __try {
                const uintptr_t riderMc = *reinterpret_cast<const uintptr_t *>(rider + 0x278);
                const uintptr_t mountMc = *reinterpret_cast<const uintptr_t *>(mount + 0x278);
                if (!riderMc || !mountMc) {
                    return false;
                }
                uint64_t riderGuid[2] {}, mountGuid[2] {};
                const uintptr_t riderId = *reinterpret_cast<const uintptr_t *>(rider + 0x28);
                const uintptr_t mountId = *reinterpret_cast<const uintptr_t *>(mount + 0x28);
                if (link && riderId && mountId) {
                    std::memcpy(riderGuid, reinterpret_cast<const void *>(riderId + 0x18), 16);
                    std::memcpy(mountGuid, reinterpret_cast<const void *>(mountId + 0x18), 16);
                }
                const int none = -1, up = 0;
                const int ridden = link ? type : -1;
                gSetMountState(riderMc, mountGuid, &ridden, &up);
                gSetMountState(mountMc, riderGuid, &none, &up);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool CallBanshee(uintptr_t rider, const float *position) {
            __try {
                // TriggerBansheeCall(mc, spawn position, CallTarget*): {float target[3]; u8 hasTarget},
                // all zero: the banshee flies to its rider (docs/re/mounts_v2.md 5.3).
                alignas(16) uint8_t target[16] {};
                gBansheeCall(*reinterpret_cast<const uintptr_t *>(rider + 0x278), position, reinterpret_cast<const float *>(target));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool Unlink(uintptr_t rider) {
            Core::Crumb("dismount", rider);
            __try {
                gDismount(*reinterpret_cast<const uintptr_t *>(rider + 0x278));
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool Teleport(uintptr_t agent, const float *position, float heading) {
            __try {
                const uintptr_t movement = *reinterpret_cast<const uintptr_t *>(agent + 0x388);
                if (!movement) {
                    return false;
                }
                using Teleport_t    = void(__fastcall *)(uintptr_t, const float *, float);
                const auto teleport = reinterpret_cast<Teleport_t>((*reinterpret_cast<void ***>(movement))[0xC8 / sizeof(void *)]);
                teleport(movement, position, heading);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    namespace {
        // --- The ikran (docs/re/mounts_v3.md B) ---
        // The unlocks are stats read through HasPerm (0x142A74DF0, ids 2/3: stats 0xE9/0xDD) and
        // HasAbility (0x142A74E60, ids 0/1: 0xE8/0xDC): answered "yes" for the session, nothing written.
        using HasStat_t = bool(__fastcall *)(uintptr_t, int);
        HasStat_t HasPerm_original    = nullptr;
        HasStat_t HasAbility_original = nullptr;

        bool __fastcall HasPerm(uintptr_t self, int id) {
            if (id == 2 || id == 3) {
                return true;
            }
            return HasPerm_original(self, id);
        }

        bool __fastcall HasAbility(uintptr_t self, int id) {
            if (id == 0 || id == 1) {
                return true;
            }
            return HasAbility_original(self, id);
        }

        // The call's placement check (0x140A9D370) refuses with code 7 ("unavailable in this area") when
        // 0x14244BB50(agent, pos, 1) says the place is blocked: answered "not blocked" for that call only.
        using Blocked_t                    = bool(__fastcall *)(uintptr_t, const float *, uint8_t);
        Blocked_t CallBlockedHere_original = nullptr;
        uintptr_t gPlacementCallSite       = 0;

        bool __fastcall CallBlockedHere(uintptr_t agent, const float *position, uint8_t flag) {
            if (reinterpret_cast<uintptr_t>(_ReturnAddress()) == gPlacementCallSite) {
                return false;
            }
            return CallBlockedHere_original(agent, position, flag);
        }

        // CanCallMount(agent, int* type, u8 force) 0x14210BC80: also refuses in some areas ("unavailable
        // in this area"): allowed everywhere for the session.
        using CanCallMount_t                  = bool(__fastcall *)(uintptr_t, int *, uint8_t);
        CanCallMount_t CanCallMount_original  = nullptr;

        bool __fastcall CanCallMount(uintptr_t agent, int *type, uint8_t force) {
            const bool allowed = CanCallMount_original(agent, type, force);
            static int traces  = 0;
            if (!allowed && traces++ < 5) {
                Core::Trace("mount: the game refused a mount call here (type %d): allowed anyway", type ? *type : -1);
            }
            return true;
        }

        // The call's failure (0x140BF97B0(mc, code, extra), written to the replicated failure block):
        // logged, to know which check refused ("unavailable in this area"...; mounts_v3.md 3.3).
        using CallFailure_t                 = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t);
        CallFailure_t CallFailure_original  = nullptr;

        int ReadCode(uintptr_t value) {
            if (value < 0x10000) {
                return static_cast<int>(value);
            }
            __try {
                return *reinterpret_cast<const int *>(value);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return -1;
            }
        }

        void __fastcall CallFailure(uintptr_t mc, uintptr_t code, uintptr_t extra) {
            static int traces = 0;
            if (traces++ < 20) {
                Core::Trace("mount: the call was refused: code %d (raw %p), extra %p", ReadCode(code), reinterpret_cast<void *>(code), reinterpret_cast<void *>(extra));
            }
            CallFailure_original(mc, code, extra);
        }

        // The game's own call (BansheeCallRequest 0x140B3D340, as the whistle's request): a 0x40-byte
        // request, kind at +0x28.
        using CallRequest_t          = void(__fastcall *)(uintptr_t, void *);
        CallRequest_t gCallRequest   = nullptr;
        using CanCallBanshee_t       = bool(__fastcall *)(uintptr_t, int *);
        CanCallBanshee_t gCanCall    = nullptr;

        bool RequestBanshee(uintptr_t agent, int *error, bool *allowed) {
            __try {
                const uintptr_t mc = *reinterpret_cast<const uintptr_t *>(agent + 0x278);
                if (!mc) {
                    return false;
                }
                *error   = 0;
                *allowed = gCanCall ? gCanCall(mc, error) : true;
                alignas(16) uint8_t request[0x40] {};
                *reinterpret_cast<int *>(request + 0x28) = 1;
                gCallRequest(mc, request);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool PrologueIs(uintptr_t address, const char *bytes, size_t size) {
            return std::memcmp(reinterpret_cast<const void *>(address), bytes, size) == 0;
        }
    } // namespace

    namespace {
        std::atomic<int> gSummon {-1};
    }

    void RequestDismount() {
        gSummon = -2;
    }

    void RequestSummon(int type) {
        gSummon = type;
    }

    namespace {
        // A summoned mount waits for its entity GUID before the mount-up: linked the same tick, it
        // was linked to GUID 0 and the ikran flew off (docs/re/riding.md).
        uintptr_t gPendingMount = 0;
        int gPendingType        = -1;
        ULONGLONG gPendingSince = 0;
    } // namespace

    void SummonPending(uintptr_t localAgent) {
        if (gPendingMount && localAgent) {
            uint64_t guid[2] {};
            const bool ready = ReadGuid(gPendingMount, guid) && (guid[0] || guid[1]);
            if (ready) {
                const bool linked = Link(localAgent, gPendingMount, 1); // instant mount-up (up 0) for both kinds
                char config[96] {"?"};
                ReadAgentConfigName(gPendingMount, config, sizeof(config));
                Core::Trace("mount: our %s ready (GUID %016llX %016llX, config %s), mounted %s", gPendingType == 0 ? "ikran" : "direhorse", static_cast<unsigned long long>(guid[0]),
                    static_cast<unsigned long long>(guid[1]), config, linked ? "yes" : "NO");
                gPendingMount = 0;
            }
            else if (GetTickCount64() - gPendingSince > 10000) {
                Core::Trace("mount: our mount never got a GUID");
                gPendingMount = 0;
            }
        }
        const int type = gSummon.exchange(-1);
        if (type == -2 && gDismount && localAgent) {
            Core::Trace("mount: we get off our mount: %s", Unlink(localAgent) ? "done" : "CRASHED (caught)");
            return;
        }
        if (type < 0 || !gSpawnMount || !gMountUp || !localAgent) {
            return;
        }
        // The ikran: called the game's way, as the whistle does: it flies in to us and we mount it
        // with the game's own interaction (mounting it straight away left it flying off).
        // (The whistle's call brought an ikran the player could not mount: a save not yet bonded. It is
        // spawned beside us and mounted at once instead, as the direhorse, with the up type that lets
        // the local player fly, docs/re/mounts_v3.md B.)
        constexpr bool kWhistle = false;
        if (kWhistle && type == 0 && gCallRequest) {
            int error = 0;
            bool allowed = false;
            const bool sent = RequestBanshee(localAgent, &error, &allowed);
            Core::Trace("mount: ikran called the whistle's way: %s (can call: %s, error %d)", sent ? "requested" : "CRASHED (caught)", allowed ? "yes" : "no", error);
            return;
        }
        Mount state {};
        state.type = static_cast<uint8_t>(type);
        float euler[3] {};
        if (!ReadPose(localAgent, state.position, euler)) {
            return;
        }
        state.euler[0] = euler[0];
        state.position[0] += 3.0f * std::sin(euler[0]);
        state.position[2] += 3.0f * std::cos(euler[0]);
        // Mounted at once: left to come to us, the game's key did not mount it (2026-11-19).
        // Getting off: the menu's Dismount (the game's key does not offer it after this mount-up).
        const uintptr_t mount = SpawnFor(localAgent, state);
        Core::Trace("mount: summoned our %s: mount %p, mounting once it has a GUID", type == 0 ? "ikran" : "direhorse", reinterpret_cast<void *>(mount));
        if (mount) {
            gPendingMount = mount;
            gPendingType  = type;
            gPendingSince = GetTickCount64();
        }
    }

    // --- Remote riding (docs/re/riding.md) ---
    // A remote rider rides on a client when its controller enters the remote riding context:
    // its client mounting component names the mount and its type, and the riding sub-state (cs+0x50
    // ground, +0x48 flying) is flagged (+4) with the mount's matrix (+0x90). The game puts that
    // state back to "on foot" every frame (RemotePose::Update), the clone being on foot on its
    // server: it is written again right after.
    namespace {
        using RemotePoseUpdate_t                     = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        RemotePoseUpdate_t RemotePoseUpdate_original = nullptr;
        using SetMountType_t                         = void(__fastcall *)(uintptr_t, const int *);
        SetMountType_t gSetMountType                 = nullptr;
        std::mutex gRidingMutex;
        std::unordered_map<uintptr_t, uint64_t> gRiderPlayer;  // rider replica -> player
        std::unordered_map<uint64_t, uintptr_t> gMountReplica; // player -> mount replica
        std::unordered_map<uintptr_t, int> gLinkedType;        // rider replica -> type linked (-1 none)
        std::unordered_map<uint64_t, bool> gRiding;

        bool LinkClient(uintptr_t rider, uintptr_t mount, int type) {
            __try {
                const uintptr_t mc = *reinterpret_cast<const uintptr_t *>(rider + 0x278);
                if (!mc) {
                    return false;
                }
                uint64_t guid[2] {};
                if (mount && !ReadGuid(mount, guid)) {
                    return false;
                }
                *reinterpret_cast<uint64_t *>(mc + 0x18) = guid[0];
                *reinterpret_cast<uint64_t *>(mc + 0x20) = guid[1];
                const int value = mount ? type : -1;
                gSetMountType(mc, &value);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool FlagRiding(uintptr_t rider, uintptr_t mount, int type) {
            __try {
                const uintptr_t cs = *reinterpret_cast<const uintptr_t *>(rider + 0x1A8);
                const uintptr_t rs = cs ? *reinterpret_cast<const uintptr_t *>(cs + (type == 1 ? 0x50 : 0x48)) : 0;
                if (!rs) {
                    return false;
                }
                *reinterpret_cast<uint8_t *>(rs + 4) = 1;
                std::memcpy(reinterpret_cast<void *>(rs + 0x90), reinterpret_cast<const void *>(mount + 0x40), 0x40);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uintptr_t AgentOfPose(uintptr_t pose) {
            __try {
                return *reinterpret_cast<const uintptr_t *>(pose);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // Riders seated the native way (the mount adapter, server thread), for their replicas here.
        struct NativeRider {
            int type             = -1;
            bool riding          = false;
            ULONGLONG changedAt  = 0;
            ULONGLONG tracedAt   = 0;
            bool afterTraced     = false;
            // Per-frame measures since the last trace line.
            uint32_t frames     = 0;
            float maxFromMatrix = 0.0f, maxAcross = 0.0f, sumAcross = 0.0f, maxJump = 0.0f;
            float lastMount[3] {};
            ULONGLONG lastMountAt = 0;
            uintptr_t replica     = 0;
            float velocity[2] {}; // the mount's horizontal velocity, smoothed over about 0.5 s
            // The rider's height above its mount: count, sum and sum of squares since the last trace.
            uint32_t heights = 0;
            double heightSum = 0.0, heightSquares = 0.0;
            // The same height on the player's own game (their pose over their mount, as they send
            // them): the reference ride.bob compares with. A rider bobs with its mount's gait (a
            // gallop: 2.37-2.60 m every 0.6 s on the owner's own game, recording 2026-11-22).
            uint32_t ownerHeights = 0;
            double ownerSum = 0.0, ownerSquares = 0.0;
        };
        std::unordered_map<uint64_t, NativeRider> gNativeRiders; // under gRidingMutex
        std::atomic_bool gAnyLinked {false};                     // gLinkedType holds a link

        uintptr_t __fastcall RemotePoseUpdate(uintptr_t self, uintptr_t a2, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8) {
            const uintptr_t result = RemotePoseUpdate_original(self, a2, a3, a4, a5, a6, a7, a8);
            // The client riding hack: the fallback's only (gFallbackPuppetMounts). Natively seated
            // riders get their riding state from their replicated blocks.
            const bool fallback = gFallbackPuppetMounts.load();
            if (!gAnyLinked.load(std::memory_order_relaxed) && (!fallback || !gAnyShown.load(std::memory_order_relaxed))) {
                return result;
            }
            const uintptr_t rider = AgentOfPose(self);
            if (!rider) {
                return result;
            }
            std::lock_guard lock(gRidingMutex);
            const auto who = gRiderPlayer.find(rider);
            if (who == gRiderPlayer.end()) {
                return result;
            }
            const uint64_t playerId = who->second;
            // The player's mount now, if they ride.
            int type        = -1;
            uintptr_t mount = 0;
            if (fallback) {
                std::lock_guard remoteLock(gRemoteMutex);
                for (const auto &shown : gShown) {
                    if (shown.playerId == playerId && shown.mount.mounted) {
                        type = shown.mount.type;
                    }
                }
            }
            if (const auto it = gMountReplica.find(playerId); type >= 0 && it != gMountReplica.end()) {
                mount = it->second;
            }
            auto &linked = gLinkedType.try_emplace(rider, -1).first->second;
            if (!mount) {
                if (linked >= 0) {
                    LinkClient(rider, 0, -1);
                    Core::Trace("mount: player %llu's character unlinked from its mount", static_cast<unsigned long long>(playerId));
                    linked = -1;
                }
                gRiding[playerId] = false;
                if (!fallback) {
                    gLinkedType.erase(rider);
                    gAnyLinked = std::any_of(gLinkedType.begin(), gLinkedType.end(), [](const auto &entry) { return entry.second >= 0; });
                }
                return result;
            }
            if (linked != type) {
                const bool ok = LinkClient(rider, mount, type);
                Core::Trace("mount: player %llu's character linked to mount replica %p (type %d) on this client: %s", static_cast<unsigned long long>(playerId), reinterpret_cast<void *>(mount), type, ok ? "yes" : "NO");
                linked = ok ? type : -2;
                if (ok) {
                    gAnyLinked = true;
                }
            }
            gRiding[playerId] = linked == type && FlagRiding(rider, mount, type);
            return result;
        }
    } // namespace

    void SetRiderReplica(uint64_t playerId, uintptr_t replica) {
        std::lock_guard lock(gRidingMutex);
        gRiderPlayer[replica] = playerId;
    }

    bool RemoteMounted(uint64_t playerId) {
        std::lock_guard lock(gRemoteMutex);
        for (const auto &shown : gShown) {
            if (shown.playerId == playerId && shown.mount.mounted) {
                return true;
            }
        }
        return false;
    }

    bool IsRiding(uint64_t playerId) {
        std::lock_guard lock(gRidingMutex);
        if (const auto it = gNativeRiders.find(playerId); it != gNativeRiders.end() && it->second.riding) {
            return true;
        }
        const auto it = gRiding.find(playerId);
        return it != gRiding.end() && it->second;
    }

    void SetNativeRider(uint64_t playerId, int type, bool riding) {
        std::lock_guard lock(gRidingMutex);
        auto &rider = gNativeRiders[playerId];
        if (rider.riding == riding && rider.type == type && rider.changedAt) {
            return;
        }
        rider.type        = type;
        rider.riding      = riding;
        rider.changedAt   = GetTickCount64();
        rider.tracedAt    = 0;
        rider.afterTraced = false;
    }

    void SetNativeMountShown(uint64_t playerId, const uint64_t guid[2], int type, bool shown) {
        std::lock_guard lock(gRemoteMutex);
        gNativeShown.erase(std::remove_if(gNativeShown.begin(), gNativeShown.end(), [&](const NativeShown &entry) { return entry.playerId == playerId; }), gNativeShown.end());
        if (shown) {
            gNativeShown.push_back({{guid[0], guid[1]}, playerId, type});
        }
        UpdateAnyShown();
    }

    void MeasureNativeRiders() {
        // Once per frame on the main thread, whatever rate the game animates each character at (a
        // far rider's replica updates its animation at 6 Hz: measured there, the mount had moved
        // between samples and the gap followed its speed; test session 2026-11-21).
        std::lock_guard lock(gRidingMutex);
        for (auto &[playerId, state] : gNativeRiders) {
            if (!state.riding || !state.replica) {
                continue;
            }
            const uintptr_t replica = state.replica;
            {
                const auto found = gMountReplica.find(playerId);
                NativeMount::ReplicaRiding now;
                float mountNow[3] {};
                if (found != gMountReplica.end() && NativeMount::ReadReplica(replica, state.type < 0 ? 1 : state.type, now) && NativeMount::ReadPosition(found->second, mountNow)) {
                    const float mx = mountNow[0] - now.matrixAt[0], my = mountNow[1] - now.matrixAt[1], mz = mountNow[2] - now.matrixAt[2];
                    const float fromMatrix = std::sqrt(mx * mx + my * my + mz * mz);
                    const float rx = now.position[0] - mountNow[0], rz = now.position[2] - mountNow[2];
                    const float across = std::sqrt(rx * rx + rz * rz);
                    const float jump   = state.frames ? std::sqrt((mountNow[0] - state.lastMount[0]) * (mountNow[0] - state.lastMount[0]) + (mountNow[2] - state.lastMount[2]) * (mountNow[2] - state.lastMount[2])) : 0.0f;
                    state.maxFromMatrix = std::max(state.maxFromMatrix, fromMatrix);
                    state.maxAcross     = std::max(state.maxAcross, across);
                    state.maxJump       = std::max(state.maxJump, jump);
                    state.sumAcross += across;
                    const double above = now.position[1] - mountNow[1];
                    ++state.heights;
                    state.heightSum += above;
                    state.heightSquares += above * above;
                    RemotePlayerPose ownerPose;
                    Shared::Entities::PlayerMount ownerMount;
                    if (PoseOfPlayer(playerId, ownerPose) && OwnerMountOf(playerId, ownerMount) && ownerMount.mounted) {
                        const double ownerAbove = ownerPose.position[1] - ownerMount.position[1];
                        ++state.ownerHeights;
                        state.ownerSum += ownerAbove;
                        state.ownerSquares += ownerAbove * ownerAbove;
                    }
                    // Counted from 1 s after the mount-up (the context takes a few frames to enter).
                    // Bounds from our own rider on our own mount (calib: lines): up to 0.91 m across.
                    // Steps are judged as speeds: the replica's animation updates come at varying rates.
                    const ULONGLONG nowMs = GetTickCount64();
                    if (nowMs - state.changedAt >= 1000) {
                        Core::Checks::Record("ride.matrix", fromMatrix < 0.25f, fromMatrix, "player %llu's mount replica %.2f m from the riding matrix", static_cast<unsigned long long>(playerId), fromMatrix);
                        // (The rider's distance across its mount is no attachment measure: our own
                        // rider, attached by the game, ranges 0 to 3 m with the animation.)
                        if (state.frames && state.lastMountAt && nowMs > state.lastMountAt) {
                            const float dt     = static_cast<float>(nowMs - state.lastMountAt) / 1000.0f;
                            const float stepX  = mountNow[0] - state.lastMount[0], stepZ = mountNow[2] - state.lastMount[2];
                            const float vSpeed = std::sqrt(state.velocity[0] * state.velocity[0] + state.velocity[1] * state.velocity[1]);
                            // Back-and-forth: a step against the way the mount has been going.
                            if (vSpeed > 1.5f) {
                                const float along = (stepX * state.velocity[0] + stepZ * state.velocity[1]) / vSpeed;
                                Core::Checks::Record("ride.backtrack", along > -0.02f, -along, "player %llu's mount stepped %.2f m back while going %.1f m/s", static_cast<unsigned long long>(playerId), -along, vSpeed);
                            }
                            const float k = std::min(1.0f, dt / 0.5f);
                            state.velocity[0] += (stepX / dt - state.velocity[0]) * k;
                            state.velocity[1] += (stepZ / dt - state.velocity[1]) * k;
                            const float speed = jump * 1000.0f / static_cast<float>(nowMs - state.lastMountAt);
                            Core::Checks::Record("ride.jump", speed < 25.0f, speed, "player %llu's mount moved %.2f m in %llu ms (%.1f m/s)", static_cast<unsigned long long>(playerId), jump,
                                static_cast<unsigned long long>(nowMs - state.lastMountAt), speed);
                        }
                    }
                    state.lastMountAt = nowMs;
                    std::memcpy(state.lastMount, mountNow, sizeof(mountNow));
                    ++state.frames;
                }
            }
        }
        // Our own rider on our own mount, measured the same way: the reference for ride.saddle.
        const uintptr_t rider = gLocalRiderAgent.load(), mount = gLocalMountAgent.load();
        static ULONGLONG since = 0, lastAt = 0;
        static uint32_t frames = 0, backtracks = 0, moving = 0;
        static float sumAcross = 0.0f, maxAcross = 0.0f, last[3] {}, velocity[2] {};
        static double heightSum = 0.0, heightSquares = 0.0;
        float riderAt[3] {}, mountAt[3] {};
        if (rider && mount && NativeMount::ReadPosition(rider, riderAt) && NativeMount::ReadPosition(mount, mountAt)) {
            const float dx = riderAt[0] - mountAt[0], dz = riderAt[2] - mountAt[2];
            const float across = std::sqrt(dx * dx + dz * dz);
            sumAcross += across;
            maxAcross = std::max(maxAcross, across);
            ++frames;
            const double above = riderAt[1] - mountAt[1];
            heightSum += above;
            heightSquares += above * above;
            const ULONGLONG nowMs = GetTickCount64();
            if (lastAt && nowMs > lastAt && nowMs - lastAt < 200) {
                const float dt    = static_cast<float>(nowMs - lastAt) / 1000.0f;
                const float stepX = mountAt[0] - last[0], stepZ = mountAt[2] - last[2];
                const float speed = std::sqrt(velocity[0] * velocity[0] + velocity[1] * velocity[1]);
                if (speed > 1.5f) {
                    ++moving;
                    backtracks += (stepX * velocity[0] + stepZ * velocity[1]) / speed <= -0.02f ? 1 : 0;
                }
                const float k = std::min(1.0f, dt / 0.5f);
                velocity[0] += (stepX / dt - velocity[0]) * k;
                velocity[1] += (stepZ / dt - velocity[1]) * k;
            }
            lastAt = nowMs;
            std::memcpy(last, mountAt, sizeof(last));
            if (!since) {
                since = nowMs;
            }
            if (nowMs - since >= 2000) {
                const double mean = heightSum / frames, sd = std::sqrt(std::max(0.0, heightSquares / frames - mean * mean));
                Core::Trace("calib: our own rider over %u frames: %.2f m across our mount on average, worst %.2f; %.2f m above (sd %.3f); our mount stepped back in %u of %u moving frames", frames,
                    sumAcross / frames, maxAcross, mean, sd, backtracks, moving);
                heightSum = heightSquares = 0.0;
                since     = nowMs;
                frames    = 0;
                backtracks = moving = 0;
                sumAcross = maxAcross = 0.0f;
            }
        }
    }

    void ObserveRiderReplica(uint64_t playerId, uintptr_t replica) {
        // The observer's side of a native mount-up (docs/re/mounts_v4.md 3.3 trace points): 1 s after
        // it, then every 2 s while riding; once 1.5 s after the dismount.
        const ULONGLONG now = GetTickCount64();
        NativeRider rider;
        uintptr_t mountReplica = 0;
        {
            std::lock_guard lock(gRidingMutex);
            if (gNativeRiders.empty()) {
                return;
            }
            const auto it = gNativeRiders.find(playerId);
            if (it == gNativeRiders.end()) {
                return;
            }
            NativeRider &state = it->second;
            state.replica = replica; // measured every frame by MeasureNativeRiders
            if (state.riding) {
                if (now - state.changedAt < 1000 || (state.tracedAt > state.changedAt && now - state.tracedAt < 2000)) {
                    return;
                }
            }
            else {
                if (state.afterTraced) {
                    gNativeRiders.erase(it);
                    return;
                }
                if (now - state.changedAt < 1500) {
                    return;
                }
                state.afterTraced = true;
            }
            state.tracedAt = now;
            rider          = state;
            state.frames        = 0;
            state.maxFromMatrix = state.maxAcross = state.sumAcross = state.maxJump = 0.0f;
            state.heights       = 0;
            state.heightSum = state.heightSquares = 0.0;
            state.ownerHeights  = 0;
            state.ownerSum = state.ownerSquares = 0.0;
            if (const auto found = gMountReplica.find(playerId); found != gMountReplica.end()) {
                mountReplica = found->second;
            }
        }
        const int type = rider.type < 0 ? 1 : rider.type;
        NativeMount::ReplicaRiding seen;
        NativeMount::ReadReplica(replica, type, seen);
        const uintptr_t expected = type == 0 ? NativeMount::kRemoteFlyingContextRva : NativeMount::kRemoteRidingContextRva;
        float mountAt[3] {};
        const bool haveMount = mountReplica && NativeMount::ReadPosition(mountReplica, mountAt);
        const float dx = seen.position[0] - mountAt[0], dz = seen.position[2] - mountAt[2];
        const float across = std::sqrt(dx * dx + dz * dz), above = seen.position[1] - mountAt[1];
        if (rider.riding) {
            Core::Checks::Record("ride.context", seen.contextRva == expected && seen.mounted, 1.0f, "player %llu's replica in context +0x%llx, its MC mounted %d", static_cast<unsigned long long>(playerId),
                static_cast<unsigned long long>(seen.contextRva), seen.mounted ? 1 : 0);
            Core::Trace("ride: replica %p of %llu riding: context +0x%llx (%s, remote %s +0x%llx), rs+4 %d, its MC mounted %d type %d partner %016llX %016llX; mount replica %p: rider %.2f m across, %.2f m above it%s",
                reinterpret_cast<void *>(replica), static_cast<unsigned long long>(playerId), static_cast<unsigned long long>(seen.contextRva), seen.contextRva == expected ? "OK" : "NOT the riding one",
                type == 0 ? "flying" : "riding", static_cast<unsigned long long>(expected), seen.flag, seen.mounted ? 1 : 0, seen.type, static_cast<unsigned long long>(seen.partner[0]),
                static_cast<unsigned long long>(seen.partner[1]), reinterpret_cast<void *>(mountReplica), haveMount ? across : -1.0f, haveMount ? above : 0.0f,
                haveMount ? (across < 1.0f && above > 0.5f && above < 3.0f ? " (on the saddle)" : " (NOT on the saddle)") : " (mount replica not seen yet)");
            {
                const double mean = rider.heights ? rider.heightSum / rider.heights : 0.0;
                const double sd   = rider.heights ? std::sqrt(std::max(0.0, rider.heightSquares / rider.heights - mean * mean)) : 0.0;
                Core::Trace("ride: replica of %llu over %u frames: mount replica up to %.2f m from the riding matrix (now %.1f %.1f %.1f), rider %.2f m across on average (worst %.2f), %.2f m above (sd %.3f), mount moved up to %.2f m in a frame",
                    static_cast<unsigned long long>(playerId), rider.frames, rider.maxFromMatrix, seen.matrixAt[0], seen.matrixAt[1], seen.matrixAt[2], rider.frames ? rider.sumAcross / rider.frames : 0.0f, rider.maxAcross,
                    mean, sd, rider.maxJump);
                // The rider's bob on its mount, against the same rider's on its owner's game.
                if (rider.heights > 20 && rider.ownerHeights > 20) {
                    const double ownerMean = rider.ownerSum / rider.ownerHeights;
                    const double ownerSd   = std::sqrt(std::max(0.0, rider.ownerSquares / rider.ownerHeights - ownerMean * ownerMean));
                    Core::Checks::Record("ride.bob", sd <= ownerSd + 0.08, static_cast<float>(sd - ownerSd),
                        "player %llu's rider: height above its mount varies by %.3f m (sd) around %.2f m here, %.3f m around %.2f m on its owner's game", static_cast<unsigned long long>(playerId), sd, mean,
                        ownerSd, ownerMean);
                }
            }
        }
        else {
            Core::Checks::Record("ride.dismount", seen.contextRva != expected && !seen.mounted, 1.0f, "player %llu's replica 1.5 s after the dismount: context +0x%llx, its MC mounted %d",
                static_cast<unsigned long long>(playerId), static_cast<unsigned long long>(seen.contextRva), seen.mounted ? 1 : 0);
            Core::Trace("ride: replica %p of %llu after the dismount: context +0x%llx (%s), rs+4 %d, its MC mounted %d type %d; %.2f m from the mount replica %p", reinterpret_cast<void *>(replica),
                static_cast<unsigned long long>(playerId), static_cast<unsigned long long>(seen.contextRva), seen.contextRva == expected ? "STILL riding" : "left the riding context", seen.flag, seen.mounted ? 1 : 0,
                seen.type, haveMount ? across : -1.0f, reinterpret_cast<void *>(mountReplica));
        }
    }

    std::string ReleaseMountOf(uint64_t playerId, uintptr_t agent, bool native) {
        Core::Crumb("mount release", playerId, agent);
        std::string report = "no puppet mount";
        for (auto it = gRidden.begin(); it != gRidden.end();) {
            if (it->playerId != playerId && it->rider != agent) {
                ++it;
                continue;
            }
            // (The fallback never links the character: only the puppet goes.)
            if (native) {
                DespawnNpc(it->record);
            }
            report = !native ? "puppet mount forgotten" : "puppet mount put away";
            it     = gRidden.erase(it);
        }
        {
            std::lock_guard lock(gRidingMutex);
            for (auto it = gRiderPlayer.begin(); it != gRiderPlayer.end();) {
                if (it->second == playerId) {
                    gLinkedType.erase(it->first);
                    it = gRiderPlayer.erase(it);
                }
                else {
                    ++it;
                }
            }
            gMountReplica.erase(playerId);
            gRiding.erase(playerId);
            gNativeRiders.erase(playerId);
        }
        {
            std::lock_guard lock(gRemoteMutex);
            gShown.erase(std::remove_if(gShown.begin(), gShown.end(), [&](const Shown &shown) { return shown.playerId == playerId; }), gShown.end());
            gNativeShown.erase(std::remove_if(gNativeShown.begin(), gNativeShown.end(), [&](const NativeShown &shown) { return shown.playerId == playerId; }), gNativeShown.end());
            UpdateAnyShown();
        }
        return report;
    }

    bool InitMounts() {
        gBase            = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
        const auto check = [](const char *name, const char *pattern, uintptr_t rva) -> uintptr_t {
            const uintptr_t found = FindPattern(pattern);
            if (found != gBase + rva) {
                Core::Trace("mount: %s found at %p, expected %p", name, reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + rva));
                return 0;
            }
            return found;
        };
        gSpawnMount  = reinterpret_cast<SpawnMount_t>(check("SpawnMountForAgent thunk", "48 83 EC 48 41 8B 01 4C 8D 4C", 0xC0B3E0));
        gMountUp     = reinterpret_cast<MountUp_t>(check("MountUp", "40 53 55 56 57 41 56 41 57 48 83 EC 58 41", 0xB7C270));
        gDismount    = reinterpret_cast<Dismount_t>(check("Dismount", "48 89 5C 24 18 48 89 74 24 20 41 56 48 83 EC 30 48 8B", 0xAD50B0));
        gCancelOrder = reinterpret_cast<CancelOrder_t>(check("CancelOrder", "85 D2 74 28 4C 8B 41 20 4D 85", 0x11CE3C0));
        gSetRotation = reinterpret_cast<SetRotation_t>(check("Entity::SetRotation", "E9 ? ? ? ? 7D 4D A7 FD 46", 0x2E023D0));
        gBansheeCall = reinterpret_cast<BansheeCall_t>(check("TriggerBansheeCall", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 50 48 8B EA 49", 0xC11830));
        gSetMountState = reinterpret_cast<SetMountState_t>(check("SetMountState", "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 8B 02 48 8B", 0xC06DC0));
        gSetMountType = reinterpret_cast<SetMountType_t>(check("SetMountType", "40 55 48 83 EC 30 8B 02 48 8B", 0x295DC80));
        const auto poseUpdate = check("RemotePose::Update", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B D9 48 8B 49 08 E8 ? ? ? ? 45 33", 0x3CB5190);
        // (The client-side riding hack: replaced by the server riding context, docs/re/mounts_v2.md.)
        constexpr bool kClientRidingHack = true; // installed; acts only for the fallback (gFallbackPuppetMounts)
        if (kClientRidingHack && poseUpdate && gSetMountType && MH_CreateHook(reinterpret_cast<void *>(poseUpdate), reinterpret_cast<LPVOID>(&RemotePoseUpdate), reinterpret_cast<void **>(&RemotePoseUpdate_original)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(poseUpdate));
        }
        Core::Trace("mount: remote riding %s", RemotePoseUpdate_original ? "hooked" : "NOT hooked");
        {
            const uintptr_t perm = gBase + 0x2A74DF0, ability = gBase + 0x2A74E60, request = gBase + 0xB3D340, canCall = gBase + 0xC0E750;
            const bool unlockOk = PrologueIs(perm, "\x48\x83\xEC\x38\x48\x8B\x41\x08\x0F\x57\xC0", 11) && PrologueIs(ability, "\x40\x55\x48\x8B\xEC\x48\x83\xEC\x30\x48\x8B\x41\x08", 13)
                                  && MH_CreateHook(reinterpret_cast<void *>(perm), reinterpret_cast<LPVOID>(&HasPerm), reinterpret_cast<void **>(&HasPerm_original)) == MH_OK
                                  && MH_CreateHook(reinterpret_cast<void *>(ability), reinterpret_cast<LPVOID>(&HasAbility), reinterpret_cast<void **>(&HasAbility_original)) == MH_OK;
            // (CanCallMount left alone: it never refused, and dismounting stopped working with it hooked.)
            const uintptr_t blocked = gBase + 0x244BB50;
            gPlacementCallSite      = gBase + 0xA9D394;
            const bool areaOk       = PrologueIs(blocked, "\x48\x8B\xC4\x48\x89\x68\x18\x57\x48\x83\xEC\x70", 12) && PrologueIs(gPlacementCallSite - 5, "\xE8", 1)
                                && MH_CreateHook(reinterpret_cast<void *>(blocked), reinterpret_cast<LPVOID>(&CallBlockedHere), reinterpret_cast<void **>(&CallBlockedHere_original)) == MH_OK;
            Core::Trace("mount: mount calls everywhere: %s", areaOk ? "yes" : "NOT hooked");
            const uintptr_t failure = gBase + 0xBF97B0;
            const bool failureOk    = PrologueIs(failure, "\x48\x89\x5C\x24\x08\x48\x89\x6C\x24\x10\x48\x89\x74\x24\x18\x48\x89\x7C\x24\x20\x41\x56\x48\x83\xEC\x30", 26)
                                   && MH_CreateHook(reinterpret_cast<void *>(failure), reinterpret_cast<LPVOID>(&CallFailure), reinterpret_cast<void **>(&CallFailure_original)) == MH_OK;
            Core::Trace("mount: call failures %s", failureOk ? "logged" : "NOT hooked");
            gCallRequest = PrologueIs(request, "\x48\x89\x54\x24\x10\x48\x89\x4C\x24\x08\x55\x56\x57\x41\x55\x48", 16) ? reinterpret_cast<CallRequest_t>(request) : nullptr;
            gCanCall     = PrologueIs(canCall, "\x48\x89\x5C\x24\x10\x48\x89\x74\x24\x18\x57\x48\x83\xEC\x20\x48", 16) ? reinterpret_cast<CanCallBanshee_t>(canCall) : nullptr;
            Core::Trace("mount: ikran unlock %s, call request %p, can-call %p", unlockOk ? "granted for the session" : "NOT hooked", reinterpret_cast<void *>(gCallRequest), reinterpret_cast<void *>(gCanCall));
        }
        gUsable      = gSpawnMount && gMountUp && gDismount && gCancelOrder;
        Core::Trace("mount: %s", gUsable ? "usable" : "NOT usable");
        return gUsable;
    }

    void ReadLocalRider(uintptr_t agent) {
        Mount mount;
        uintptr_t mountAgent = 0;
        if (!ReadRiding(agent, &mount, &mountAgent)) {
            return;
        }
        static uint8_t lastMounted = 0;
        if (mount.mounted != lastMounted) {
            lastMounted = mount.mounted;
            char config[128] {};
            if (!mountAgent || !ReadAgentConfigName(mountAgent, config, sizeof(config))) {
                std::snprintf(config, sizeof(config), "?");
            }
            // Its config: remote riders get an NPC of a mount config (server_world.h MountConfigOf),
            // which may not be the model ours is (saddle height).
            Core::Trace("mount: we %s (type %u, mount %p, config %s)", mount.mounted ? "mounted" : "dismounted", mount.type, reinterpret_cast<void *>(mountAgent), config);
        }
        gLocalMountAgent = mountAgent;
        gLocalRiderAgent = mount.mounted && mountAgent ? agent : 0;
        std::lock_guard lock(gLocalMutex);
        gLocal.mounted = mount.mounted;
        gLocal.type    = mount.type;
        // The mount not resolved yet: where the rider is will do.
        if (mount.mounted && !mountAgent) {
            ReadPose(agent, gLocal.position, gLocal.euler);
        }
        gLocal.ridingKnown = mount.mounted && ReadRidingState(agent, mount.type, gLocal.riding) ? 1 : 0;
    }

    bool IsLocalMount(uintptr_t agent) {
        return agent && agent == gLocalMountAgent.load(std::memory_order_relaxed);
    }

    void ReadLocalMount(uintptr_t self, uintptr_t agent) {
        float position[3], euler[3];
        if (!ReadPose(agent, position, euler)) {
            return;
        }
        const uintptr_t vars = NpcVars(self);
        if (vars && !gRecordsKnown.load(std::memory_order_relaxed)) {
            static bool searched = false;
            if (!searched) {
                searched = true;
                FindRecords(vars);
                gRecordsKnown.store(gRecordCount > 0, std::memory_order_release);
            }
        }
        std::lock_guard lock(gLocalMutex);
        std::memcpy(gLocal.position, position, sizeof(position));
        std::memcpy(gLocal.euler, euler, sizeof(euler));
        if (vars && gRecordsKnown.load(std::memory_order_relaxed) && CopyBlock(vars, gLocalBlock, nullptr, true)) {
            gLocalKnown = true;
        }
    }

    bool AnyRemoteMount() {
        return gAnyShown.load(std::memory_order_relaxed);
    }

    bool ShowRemoteMount(uintptr_t self, uintptr_t agent) {
        uint64_t guid[2] {};
        if (!ReadGuid(agent, guid)) {
            return false;
        }
        Shown shown {};
        {
            std::lock_guard lock(gRemoteMutex);
            const auto it = std::find_if(gShown.begin(), gShown.end(), [&](const Shown &candidate) {
                return candidate.guid[0] == guid[0] && candidate.guid[1] == guid[1];
            });
            if (it != gShown.end()) {
                shown = *it;
            }
            else {
                // A natively seated rider's mount: the game places it (the remote riding context, from
                // the rider's riding state); only its animation is copied here.
                const auto native = std::find_if(gNativeShown.begin(), gNativeShown.end(), [&](const NativeShown &candidate) {
                    return candidate.guid[0] == guid[0] && candidate.guid[1] == guid[1];
                });
                if (native == gNativeShown.end()) {
                    return false;
                }
                shown.playerId      = native->playerId;
                shown.mount.mounted = 1;
                shown.mount.type    = static_cast<uint8_t>(native->type);
                shown.linked        = true;
            }
        }
        static std::atomic<uintptr_t> traced {0};
        if (traced.exchange(agent) != agent) {
            float where[3] {}, euler[3] {};
            ReadPose(agent, where, euler);
            Core::Trace("mount: replica %p of player %llu's mount found at %.1f %.1f %.1f, %s", reinterpret_cast<void *>(agent), static_cast<unsigned long long>(shown.playerId), where[0], where[1], where[2],
                shown.linked ? "left to the game (native riding)" : "placed by hand (fallback)");
        }
        {
            std::lock_guard lock(gRidingMutex);
            gMountReplica[shown.playerId] = agent;
        }
        // Fallback: placed where the remote player's mount is, turned as it is (pitch and roll for the
        // ikran). Natively seated: the game places it from the rider's riding state.
        if (!shown.linked) {
            if (gSetRotation) {
                Rotate(agent, shown.mount.euler);
            }
            PlaceEntity(agent, shown.mount.position, shown.mount.euler[0]);
        }
        const uintptr_t vars = NpcVars(self);
        if (!vars || !gRecordsKnown.load(std::memory_order_acquire)) {
            return true;
        }
        std::lock_guard lock(gRemoteMutex);
        const auto it = gRemote.find(shown.playerId);
        if (it == gRemote.end()) {
            return true;
        }
        Remote &remote      = *it->second;
        const ULONGLONG now = GetTickCount64();
        while (!remote.pending.empty() && now - remote.pending.front().first >= 100) {
            Decode(remote, remote.pending.front().second);
            remote.pending.pop_front();
        }
        // A natively seated rider's mount is animated by its riding context: our copy only under the
        // test switch (A/B in test sessions).
        if (!shown.linked || Core::TestSwitches::gMountAnimCopy.load()) {
            CopyBlock(vars, remote.block, remote.known, false);
        }
        return true;
    }

    uintptr_t MountReplicaOf(uint64_t playerId) {
        std::lock_guard lock(gRidingMutex);
        const auto it = gMountReplica.find(playerId);
        return it != gMountReplica.end() ? it->second : 0;
    }

    Mount GetLocalMount() {
        std::lock_guard lock(gLocalMutex);
        return gLocal;
    }

    std::string CaptureMountAnimation(bool all) {
        std::string out;
        if (!gRecordsKnown.load(std::memory_order_acquire)) {
            return out;
        }
        std::lock_guard lock(gLocalMutex);
        if (!gLocalKnown || !gLocal.mounted) {
            return out;
        }
        all = all || !gSentAny;
        out.append(4, '\0'); // no stance for a mount
        out.append(2, '\0'); // count, set below
        uint16_t count = 0;
        for (size_t i = 0; i < gRecordCount; ++i) {
            const Record &r = gRecords[i];
            if (r.size > 0xFFFF || (!all && std::memcmp(gLocalBlock + r.value, gSentBlock + r.value, r.size) == 0)) {
                continue;
            }
            const auto index = static_cast<uint16_t>(i);
            const auto size  = static_cast<uint16_t>(r.size);
            out.append(reinterpret_cast<const char *>(&index), 2);
            out.append(reinterpret_cast<const char *>(&size), 2);
            out.append(reinterpret_cast<const char *>(gLocalBlock + r.value), r.size);
            ++count;
        }
        if (count == 0) {
            return {};
        }
        std::memcpy(out.data() + 4, &count, 2);
        std::memcpy(gSentBlock, gLocalBlock, sizeof(gSentBlock));
        gSentAny = true;
        return out;
    }

    void ApplyMountAnimation(uint64_t playerId, const std::string &data) {
        std::lock_guard lock(gRemoteMutex);
        auto &remote = gRemote[playerId];
        if (!remote) {
            remote = std::make_unique<Remote>();
        }
        remote->pending.emplace_back(GetTickCount64(), data);
        while (remote->pending.size() > 64) {
            remote->pending.pop_front();
        }
    }

    void ProcessMounts(const std::vector<RiderInfo> &riders) {
        // A remote player's mount is an NPC of the same kind, spawned beside their character as
        // the NPC puppets were, and placed on their mount's pose: the mount the game spawns for a
        // player stayed at 0,0,0 for our characters (2026-11-17), out of every client's reach.
        const ULONGLONG now = GetTickCount64();
        std::vector<Shown> shown;
        for (const auto &rider : riders) {
            auto it = std::find_if(gRidden.begin(), gRidden.end(), [&](const Ridden &r) {
                return r.playerId == rider.playerId;
            });
            // Put away too when its player got a new character (respawn): the mount belonged to the
            // old one, retired (a respawn while riding crashed, 2026-11-18).
            if (it != gRidden.end() && (!rider.mount.mounted || it->type != rider.mount.type || it->rider != rider.agent)) {
                DespawnNpc(it->record);
                Core::Trace("mount: player %llu's mount put away", static_cast<unsigned long long>(rider.playerId));
                gRidden.erase(it);
                it = gRidden.end();
            }
            if (!rider.mount.mounted) {
                continue;
            }
            if (it == gRidden.end()) {
                static ULONGLONG lastTry = 0;
                if (now - lastTry < 1000) {
                    continue;
                }
                lastTry            = now;
                const char *config = rider.mount.type == 0 ? "wildlife_banshee_donothing" : "wildlife_direhorse_friendly_mounted";
                uintptr_t record   = 0;
                const uintptr_t mount = SpawnNpcAt(config, rider.mount.position, rider.mount.euler[0], &record);
                Core::Trace("mount: player %llu's mount (%s): %p", static_cast<unsigned long long>(rider.playerId), config, reinterpret_cast<void *>(mount));
                if (!mount) {
                    continue;
                }
                // Never linked: the fallback leaves the character on foot on our server (the native way
                // is the mount adapter's, features/player/player_mount.h).
                Ridden ridden {};
                ridden.playerId = rider.playerId;
                ridden.rider    = rider.agent;
                ridden.mount    = mount;
                ridden.record   = record;
                ridden.type     = rider.mount.type;
                ridden.spawnedAt = now;
                gRidden.push_back(ridden);
                it = gRidden.end() - 1;
            }
            // The server's copy only follows from afar (keeps it in every client's reach): each
            // teleport put the mount's animation back to idle. Clients place it every frame.
            if (now - it->placedAt >= 1000) {
                float where[3] {}, euler[3] {};
                ReadPose(it->mount, where, euler);
                const float dx = where[0] - rider.mount.position[0], dz = where[2] - rider.mount.position[2];
                if (dx * dx + dz * dz > 40.0f * 40.0f) {
                    it->placedAt = now;
                    Teleport(it->mount, rider.mount.position, rider.mount.euler[0]);
                }
            }
            Shown entry {};
            if (ReadGuid(it->mount, entry.guid)) {
                entry.playerId = rider.playerId;
                entry.mount    = rider.mount;
                entry.linked   = false;
                shown.push_back(entry);
            }
        }
        // Players gone (or no longer listed): their mount put away too (a disconnect crashed the game).
        for (auto it = gRidden.begin(); it != gRidden.end();) {
            const bool listed = std::any_of(riders.begin(), riders.end(), [&](const RiderInfo &rider) {
                return rider.playerId == it->playerId;
            });
            if (listed) {
                ++it;
                continue;
            }
            DespawnNpc(it->record);
            Core::Trace("mount: player %llu gone: their mount put away", static_cast<unsigned long long>(it->playerId));
            it = gRidden.erase(it);
        }
        std::lock_guard lock(gRemoteMutex);
        gShown = std::move(shown);
        UpdateAnyShown();
    }
} // namespace AvatarMP::Game
