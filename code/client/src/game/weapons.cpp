#include <utils/safe_win32.h>

#include "weapons.h"

#include "patterns.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <deque>
#include <string>

#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace AvatarMP::Game {
    // When our player last fired (any weapon): damage on server NPCs' copies counts as ours only then.
    std::atomic<ULONGLONG> gLocalShotAt {0};
    bool LocalPlayerFiredLately(uint64_t withinMs) {
        const ULONGLONG at = gLocalShotAt.load();
        return at && GetTickCount64() - at < withinMs;
    }

    namespace {
        uintptr_t gBase = 0;

        // Build-specific (docs/re/weapons.md sections 1, 2 and 8).
        constexpr uintptr_t kServerWeaponVtableRva = 0x59E0B88;
        constexpr uintptr_t kRemoteWeaponVtableRva = 0x6300510;
        constexpr uintptr_t kDescVtableRva         = 0x58DCEC0;
        constexpr uintptr_t kDescSubVtableRva      = 0x58DCEA8;
        constexpr uintptr_t kDescAmmoVtableRva     = 0x58DCE90;
        constexpr size_t kDescSize                 = 0xF0;
        constexpr size_t kBlockSize                = 0x260;

        using OnWeaponState_t        = void(__fastcall *)(uintptr_t, void *);
        OnWeaponState_t gOnWeaponState = nullptr;
        bool gResolved                 = false;

        void Resolve() {
            if (gResolved) {
                return;
            }
            gResolved           = true;
            gBase               = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const auto handler  = FindPattern("48 89 5C 24 20 48 89 54 24 10 55 56 57 41 54 41 55 41 56 41 57 48 83 EC 30 4C");
            gOnWeaponState      = handler == gBase + 0x3C92600 ? reinterpret_cast<OnWeaponState_t>(handler) : nullptr;
            Core::Trace("weapon: remote OnWeaponState at %p (expected %p)", reinterpret_cast<void *>(handler), reinterpret_cast<void *>(gBase + 0x3C92600));
        }

        bool ReadGuarded(uintptr_t agent, Weapon *out) {
            __try {
                const uintptr_t w = *reinterpret_cast<const uintptr_t *>(agent + 0x250);
                if (!w || *reinterpret_cast<const uintptr_t *>(w) != gBase + kServerWeaponVtableRva) {
                    return false;
                }
                const uintptr_t block = *reinterpret_cast<const uintptr_t *>(w + 0x3FE0);
                if (!block) {
                    return false;
                }
                const uintptr_t desc = block + 0x30;
                std::memcpy(out->type, reinterpret_cast<const void *>(desc + 0x90), 16);
                std::memcpy(out->instance, reinterpret_cast<const void *>(desc + 0x80), 16);
                const auto readItem = [](uintptr_t d, Shared::Entities::PlayerWeaponItem *item) {
                    std::memcpy(item->type, reinterpret_cast<const void *>(d + 0x90), 16);
                    std::memcpy(item->skins, reinterpret_cast<const void *>(d + 0x08), 48);
                    std::memcpy(item->fields, reinterpret_cast<const void *>(d + 0xA0), 0x2C);
                };
                readItem(desc, &out->item);
                const uintptr_t parts = *reinterpret_cast<const uintptr_t *>(desc + 0x38);
                uint32_t count        = *reinterpret_cast<const uint32_t *>(desc + 0x40) & 0x7FFFFFFF;
                if (count > Weapon::kMaxParts) {
                    count = Weapon::kMaxParts;
                }
                out->partCount = static_cast<uint8_t>(parts ? count : 0);
                for (uint32_t i = 0; i < out->partCount; ++i) {
                    std::memcpy(out->parts[i], reinterpret_cast<const void *>(parts + i * kDescSize + 0x90), 16);
                    readItem(parts + i * kDescSize, &out->partItems[i]);
                }
                out->loadout = *reinterpret_cast<const uint8_t *>(block + 0x230);
                out->inHand  = *reinterpret_cast<const uint8_t *>(block + 0x248);
                static const uint8_t zero[16] {};
                out->present = std::memcmp(out->type, zero, 16) != 0 ? 1 : 0;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // A weapon description in our own memory (docs/re/weapons.md section 2): vtables, the
        // instance and type GUIDs, and the parts (inline storage, never freed by the game).
        void FillDesc(uint8_t *desc, const uint8_t *type, const uint8_t *instance, uint8_t *parts, uint32_t partCount, const Shared::Entities::PlayerWeaponItem *item) {
            std::memset(desc, 0, kDescSize);
            *reinterpret_cast<uintptr_t *>(desc + 0x00) = gBase + kDescVtableRva;
            *reinterpret_cast<uintptr_t *>(desc + 0x68) = gBase + kDescSubVtableRva;
            *reinterpret_cast<uintptr_t *>(desc + 0xD0) = gBase + kDescAmmoVtableRva;
            if (parts && partCount) {
                *reinterpret_cast<uint8_t **>(desc + 0x38)  = parts;
                *reinterpret_cast<uint32_t *>(desc + 0x40) = partCount;
                *reinterpret_cast<uint32_t *>(desc + 0x44) = partCount | 0x80000000u;
            }
            if (item) {
                std::memcpy(desc + 0x08, item->skins, 48);
                std::memcpy(desc + 0xA0, item->fields, 0x2C);
            }
            std::memcpy(desc + 0x80, instance, 16);
            std::memcpy(desc + 0x90, type, 16);
            desc[0xEA] = 1; // no ammo block
        }

        // Per remote player: the block handed to the replica (kept alive), and what it holds.
        struct Shown {
            alignas(16) uint8_t block[kBlockSize] {};
            alignas(16) uint8_t parts[Weapon::kMaxParts][kDescSize] {};
            Weapon weapon;
            uint8_t instance[16] {};
            ULONGLONG at = 0;
            // After its character changed clothes: its weapon is put away, then given again (the
            // rebuilt body left the one in hand floating where it was).
            ULONGLONG refreshAt = 0;
        };
        std::mutex gMutex;
        std::unordered_map<uint64_t, std::unique_ptr<Shown>> gShown;

        bool CallOnWeaponState(uintptr_t rw, void *block) {
            __try {
                gOnWeaponState(rw, block);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // The replica's weapon component, and whether its loadout still holds our weapon.
        uintptr_t RemoteWeapon(uintptr_t replica, const uint8_t *instance, bool *holds, bool *inHandsNow) {
            __try {
                const uintptr_t rw = *reinterpret_cast<const uintptr_t *>(replica + 0x250);
                if (!rw || *reinterpret_cast<const uintptr_t *>(rw) != gBase + kRemoteWeaponVtableRva) {
                    return 0;
                }
                const uintptr_t loadout = *reinterpret_cast<const uintptr_t *>(rw + 0x3E88);
                const uintptr_t handle  = loadout ? *reinterpret_cast<const uintptr_t *>(loadout + 0x10) : 0;
                *holds                  = handle && std::memcmp(reinterpret_cast<const void *>(handle + 0x18), instance, 16) == 0;
                // In hand too: the server's own (empty) weapon state, sent again when the
                // character changes clothes, empties the hands.
                *inHandsNow = *reinterpret_cast<const uintptr_t *>(rw + 0x3E40 + 0x18) != 0;
                return rw;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }
    } // namespace

    bool ReadWeapon(uintptr_t agent, Weapon &weapon) {
        Resolve();
        weapon = {};
        return ReadGuarded(agent, &weapon);
    }

    void ShowWeapon(uintptr_t replica, uint64_t playerId, const Weapon &weapon) {
        Resolve();
        if (!gOnWeaponState || !weapon.present) {
            return;
        }
        std::lock_guard lock(gMutex);
        auto &shown = gShown[playerId];
        if (!shown) {
            shown = std::make_unique<Shown>();
        }
        // Its item ids: the sender's, made apart per remote player so they never meet ours.
        uint8_t instance[16];
        std::memcpy(instance, weapon.instance, 16);
        for (int i = 0; i < 8; ++i) {
            instance[i] ^= static_cast<uint8_t>(playerId >> (i * 8)) ^ 0xA5;
        }
        bool holds = false, inHandsNow = false;
        const uintptr_t rw  = RemoteWeapon(replica, instance, &holds, &inHandsNow);
        holds               = holds && (!weapon.inHand || inHandsNow);
        const ULONGLONG now = GetTickCount64();
        bool putAway        = false;
        if (rw && shown->refreshAt && now >= shown->refreshAt && now - shown->at >= 500) {
            shown->refreshAt = 0;
            putAway          = weapon.inHand != 0;
            if (!putAway) {
                shown->weapon = {};
            }
        }
        if (!putAway && (!rw || (shown->weapon == weapon && holds) || now - shown->at < 500)) {
            return;
        }
        shown->at = now;
        for (uint8_t i = 0; i < weapon.partCount && i < Weapon::kMaxParts; ++i) {
            uint8_t partInstance[16];
            std::memcpy(partInstance, instance, 16);
            partInstance[15] ^= static_cast<uint8_t>(0x40 + i);
            FillDesc(shown->parts[i], weapon.parts[i], partInstance, nullptr, 0, &weapon.partItems[i]);
        }
        std::memset(shown->block, 0, kBlockSize);
        FillDesc(shown->block + 0x30, weapon.type, instance, weapon.partCount ? &shown->parts[0][0] : nullptr, weapon.partCount, &weapon.item);
        shown->block[0x230] = weapon.loadout;
        shown->block[0x248] = putAway ? 0 : weapon.inHand;
        const bool ok       = CallOnWeaponState(rw, shown->block);
        shown->weapon       = weapon;
        if (putAway) {
            // Given again in hand on the next update.
            shown->weapon.inHand = 0;
        }
        std::memcpy(shown->instance, instance, 16);
        uint64_t g[2];
        std::memcpy(g, weapon.type, 16);
        Core::Trace("weapon: replica %p of player %llu given weapon %016llX%016llX (%u parts, in hand %u): %s", reinterpret_cast<void *>(replica), static_cast<unsigned long long>(playerId), static_cast<unsigned long long>(g[0]),
            static_cast<unsigned long long>(g[1]), weapon.partCount, weapon.inHand, ok ? "done" : "CRASHED (caught)");
    }
    void RefreshWeapon(uint64_t playerId) {
        std::lock_guard lock(gMutex);
        auto &shown = gShown[playerId];
        if (!shown) {
            shown = std::make_unique<Shown>();
        }
        shown->refreshAt = GetTickCount64() + 1500;
    }

    namespace {
        constexpr size_t kShotEntry = 0x120;

        // Server shots handler (W, ctx, msg): msg+0x38 entries, msg+0x40 count.
        using ShotsRequest_t                   = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        ShotsRequest_t ShotsRequest_original   = nullptr;
        // Server launch-projectiles handler (W, msg): msg+0x30 entry pointers, msg+0x38 count.
        using LaunchRequest_t                  = uintptr_t(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        LaunchRequest_t LaunchRequest_original = nullptr;
        // Remote OnShots (RW, unused, msg).
        using OnShots_t       = void(__fastcall *)(uintptr_t, uintptr_t, void *);
        OnShots_t gOnShots    = nullptr;
        std::atomic<uintptr_t> gShooter {0};

        std::mutex gShotsMutex;
        std::string gLocalShots;
        std::unordered_map<uint64_t, std::deque<std::string>> gRemoteShots;

        bool CopyShots(uintptr_t msg, std::string *out) {
            __try {
                const uintptr_t entries = *reinterpret_cast<const uintptr_t *>(msg + 0x38);
                uint32_t count          = *reinterpret_cast<const uint32_t *>(msg + 0x40);
                if (!entries || !count) {
                    return false;
                }
                if (count > 16) {
                    count = 16;
                }
                const size_t at = out->size();
                out->append(reinterpret_cast<const char *>(entries), count * kShotEntry);
                for (uint32_t i = 0; i < count; ++i) {
                    char *entry = out->data() + at + i * kShotEntry;
                    // Hit entity: none. +0x60 is the reference object's vtable, kept: the game copies
                    // the entry through it (zeroed, the copy crashed at 0x1431C4F76).
                    std::memset(entry + 0x68, 0, 0x11);
                    // +0xF0 is an object too (vtable first, copied through it at 0x143C92CEB): kept.
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uintptr_t AgentOf(uintptr_t w) {
            __try {
                return *reinterpret_cast<const uintptr_t *>(w + 0x08);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        uintptr_t __fastcall ShotsRequest(uintptr_t w, uintptr_t ctx, uintptr_t msg, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8) {
            if (gShooter.load() && AgentOf(w) == gShooter.load()) {
                std::lock_guard lock(gShotsMutex);
                if (gLocalShots.size() < 16 * kShotEntry) {
                    CopyShots(msg, &gLocalShots);
                }
            }
            return ShotsRequest_original(w, ctx, msg, a4, a5, a6, a7, a8);
        }

        uintptr_t __fastcall LaunchRequest(uintptr_t w, uintptr_t msg, uintptr_t a3, uintptr_t a4, uintptr_t a5, uintptr_t a6, uintptr_t a7, uintptr_t a8) {
            if (gShooter.load() && AgentOf(w) == gShooter.load()) {
                gLocalShotAt.store(GetTickCount64());
                static std::atomic<int> traces {0};
                if (traces.fetch_add(1) < 50) {
                    Core::Trace("weapon: we launched projectiles (msg %p)", reinterpret_cast<void *>(msg));
                }
            }
            return LaunchRequest_original(w, msg, a3, a4, a5, a6, a7, a8);
        }

        void *gShotFault = nullptr;
        int Fault(EXCEPTION_POINTERS *info, int line) {
            gShotFault = info->ExceptionRecord->ExceptionAddress;
            return Core::ExceptFilter(info, __FILE__, line);
        }

        bool CallOnShots(uintptr_t rw, void *msg) {
            __try {
                gOnShots(rw, 0, msg);
                return true;
            }
            __except (Fault(GetExceptionInformation(), __LINE__)) {
                return false;
            }
        }

        // The replica's weapon in hands (its handle), if it can fire effects.
        uintptr_t InHands(uintptr_t replica, uintptr_t *rwOut) {
            __try {
                const uintptr_t rw = *reinterpret_cast<const uintptr_t *>(replica + 0x250);
                if (!rw || *reinterpret_cast<const uintptr_t *>(rw) != gBase + kRemoteWeaponVtableRva) {
                    return 0;
                }
                const uintptr_t hands = *reinterpret_cast<const uintptr_t *>(rw + 0x3E40);
                if (!hands || !*reinterpret_cast<const uintptr_t *>(hands + 0x28) || !*reinterpret_cast<const uintptr_t *>(rw + 0x3E50) || !*reinterpret_cast<const uintptr_t *>(rw + 0x3E58)) {
                    return 0;
                }
                *rwOut = rw;
                return hands;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }
    } // namespace

    namespace {
        constexpr size_t kArrowRecord = 0xD0;
        // Client OnProjectilesLaunched(ctx, msg): msg+0x28 records, msg+0x30 count.
        using OnLaunched_t                = void(__fastcall *)(uintptr_t, void *);
        OnLaunched_t OnLaunched_original  = nullptr;
        using SetWeaponSlot_t             = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t);
        SetWeaponSlot_t gSetWeaponSlot    = nullptr;
        std::atomic<uintptr_t> gLaunchContext {0};
        std::atomic<uintptr_t> gLocalCharacter {0};
        std::string gLocalArrows; // under gShotsMutex
        std::unordered_map<uint64_t, std::deque<std::string>> gRemoteArrows;
        std::unordered_map<uint64_t, uintptr_t> gReplicaOf;

        bool GuidOf(uintptr_t agent, uint64_t *guid) {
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

        bool CopyOurArrows(void *msg, const uint64_t *ours, std::string *out) {
            __try {
                const auto *records = *reinterpret_cast<const uint8_t *const *>(reinterpret_cast<uint8_t *>(msg) + 0x28);
                const uint32_t count = *reinterpret_cast<const uint32_t *>(reinterpret_cast<uint8_t *>(msg) + 0x30);
                for (uint32_t i = 0; records && i < count && i < 16; ++i) {
                    const uint8_t *record = records + i * kArrowRecord;
                    if (std::memcmp(record + 0x10, ours, 16) == 0) {
                        out->append(reinterpret_cast<const char *>(record), kArrowRecord);
                    }
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void __fastcall OnLaunched(uintptr_t context, void *msg) {
            gLaunchContext = context;
            uint64_t ours[2] {};
            if (const uintptr_t me = gLocalCharacter.load(); me && GuidOf(me, ours)) {
                std::lock_guard lock(gShotsMutex);
                if (gLocalArrows.size() < 16 * kArrowRecord) {
                    CopyOurArrows(msg, ours, &gLocalArrows);
                }
            }
            OnLaunched_original(context, msg);
        }

        // The replica's weapon slot (RW+0x3E40, 0x38 bytes): valid when it has a fire profile
        // (+0x18); filled from its loadout otherwise.
        bool ReadySlot(uintptr_t replica) {
            __try {
                const uintptr_t rw = *reinterpret_cast<const uintptr_t *>(replica + 0x250);
                if (!rw || *reinterpret_cast<const uintptr_t *>(rw) != gBase + kRemoteWeaponVtableRva) {
                    return false;
                }
                const uintptr_t slot = rw + 0x3E40;
                if (*reinterpret_cast<const uintptr_t *>(slot + 0x18)) {
                    return true;
                }
                const uintptr_t loadout = *reinterpret_cast<const uintptr_t *>(rw + 0x3E88);
                if (!loadout || !gSetWeaponSlot) {
                    return false;
                }
                gSetWeaponSlot(slot, loadout + 0x10, loadout + 0x18);
                return *reinterpret_cast<const uintptr_t *>(slot + 0x18) != 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // What the handler checks first (docs/re/arrows.md, 0x1435B83D0): the shooter found from the
        // record's id (0x1428E33C0 then 0x143686C70 on the context), and the weapon in its hands
        // matching the record's weapon type (0x14244B010).
        using IdOf_t        = uintptr_t(__fastcall *)(const void *);
        using AgentOfId_t   = uintptr_t(__fastcall *)(uintptr_t, uintptr_t);
        using Compatible_t  = uint8_t(__fastcall *)(uintptr_t, const void *);
        bool Diagnose(uintptr_t context, const uint8_t *record, uintptr_t replica, uintptr_t *shooter, int *compatible) {
            __try {
                const uintptr_t id = reinterpret_cast<IdOf_t>(gBase + 0x28E33C0)(record + 8);
                *shooter           = reinterpret_cast<AgentOfId_t>(gBase + 0x3686C70)(*reinterpret_cast<const uintptr_t *>(context), id);
                const uintptr_t rw = *reinterpret_cast<const uintptr_t *>(replica + 0x250);
                const uintptr_t h  = *reinterpret_cast<const uintptr_t *>(rw + 0x3E40);
                const uintptr_t item = h ? *reinterpret_cast<const uintptr_t *>(h + 0x28) : 0;
                *compatible        = item ? reinterpret_cast<Compatible_t>(gBase + 0x244B010)(item, record + 0x38) : -1;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool CallLaunched(uintptr_t context, void *msg) {
            __try {
                OnLaunched_original(context, msg);
                return true;
            }
            __except (Fault(GetExceptionInformation(), __LINE__)) {
                return false;
            }
        }
    } // namespace

    void SetLocalCharacter(uintptr_t agent) {
        gLocalCharacter = agent;
    }

    void SetReplicaOf(uint64_t playerId, uintptr_t replica) {
        std::lock_guard lock(gShotsMutex);
        gReplicaOf[playerId] = replica;
    }

    void ForgetReplicaOf(uint64_t playerId) {
        std::lock_guard lock(gShotsMutex);
        gReplicaOf.erase(playerId);
    }

    void ForgetWeaponsOf(uint64_t playerId) {
        {
            std::lock_guard lock(gMutex);
            gShown.erase(playerId);
        }
        std::lock_guard lock(gShotsMutex);
        gReplicaOf.erase(playerId);
        gRemoteShots.erase(playerId);
        gRemoteArrows.erase(playerId);
    }

    std::string TakeLocalArrows() {
        std::lock_guard lock(gShotsMutex);
        std::string out;
        out.swap(gLocalArrows);
        return out;
    }

    void QueueRemoteArrows(uint64_t playerId, const std::string &records) {
        std::lock_guard lock(gShotsMutex);
        auto &queue = gRemoteArrows[playerId];
        if (queue.size() < 32) {
            queue.push_back(records);
        }
    }

    void PlayArrows() {
        const uintptr_t context = gLaunchContext.load();
        if (!OnLaunched_original || !context) {
            return;
        }
        std::vector<std::pair<uintptr_t, std::string>> toPlay;
        {
            std::lock_guard lock(gShotsMutex);
            for (auto &[playerId, queue] : gRemoteArrows) {
                const auto replica = gReplicaOf.find(playerId);
                while (!queue.empty()) {
                    if (replica != gReplicaOf.end()) {
                        toPlay.emplace_back(replica->second, std::move(queue.front()));
                    }
                    queue.pop_front();
                }
            }
        }
        for (auto &[replica, records] : toPlay) {
            uint64_t shooter[2] {};
            if (!GuidOf(replica, shooter)) {
                continue;
            }
            const bool ready = ReadySlot(replica);
            const size_t count = records.size() / kArrowRecord;
            for (size_t i = 0; i < count; ++i) {
                uint8_t *record = reinterpret_cast<uint8_t *>(records.data()) + i * kArrowRecord;
                *reinterpret_cast<uintptr_t *>(record + 0x00) = gBase + 0x5F6C800;
                *reinterpret_cast<uintptr_t *>(record + 0x08) = gBase + 0x5F6C7E8;
                std::memcpy(record + 0x10, shooter, 16);
                record[0x20] = 0;
                std::memset(record + 0x28, 0, 16); // no target
                record[0xB8] = 0;
            }
            static std::atomic<int> diagnosed {0};
            if (diagnosed.fetch_add(1) < 10) {
                uintptr_t found = 0;
                int compatible  = -2;
                const bool ok   = Diagnose(context, reinterpret_cast<const uint8_t *>(records.data()), replica, &found, &compatible);
                Core::Trace("weapon: arrow check: shooter found %p (replica %p)%s, weapon matches %d", reinterpret_cast<void *>(found), reinterpret_cast<void *>(replica), ok ? "" : " CRASHED", compatible);
            }
            alignas(16) uint8_t msg[0x100] {};
            *reinterpret_cast<uint8_t **>(msg + 0x28) = reinterpret_cast<uint8_t *>(records.data());
            *reinterpret_cast<uint32_t *>(msg + 0x30) = static_cast<uint32_t>(count);
            const bool ok = CallLaunched(context, msg);
            static std::atomic<int> traces {0};
            if (traces.fetch_add(1) < 30 || !ok) {
                Core::Trace("weapon: %zu arrow(s) replayed for replica %p (weapon slot %s): %s (fault %p)", count, reinterpret_cast<void *>(replica), ready ? "ready" : "EMPTY", ok ? "done" : "CRASHED (caught)", ok ? nullptr : gShotFault);
            }
        }
    }

    bool InitShots(uintptr_t) {
        Resolve();
        const auto shots  = FindPattern("4C 89 44 24 18 48 89 4C 24 08 55 53 56 57 41 56 48");
        const auto launch = FindPattern("48 89 54 24 10 48 89 4C 24 08 55 53 56 41 57 48 8D AC 24 F8");
        const auto play   = FindPattern("40 55 53 41 55 41 57 48 8D AC 24 B8 FE FF FF 48 81 EC 48 02 00 00 4C");
        gOnShots          = play == gBase + 0x3C928C0 ? reinterpret_cast<OnShots_t>(play) : nullptr;
        bool ok           = gOnShots != nullptr;
        if (shots == gBase + 0xEC5BB0 && MH_CreateHook(reinterpret_cast<void *>(shots), reinterpret_cast<LPVOID>(&ShotsRequest), reinterpret_cast<void **>(&ShotsRequest_original)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(shots));
        }
        else {
            ok = false;
        }
        if (launch == gBase + 0xEC0A10 && MH_CreateHook(reinterpret_cast<void *>(launch), reinterpret_cast<LPVOID>(&LaunchRequest), reinterpret_cast<void **>(&LaunchRequest_original)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(launch));
        }
        const auto launched = FindPattern("48 8B C4 48 89 50 10 48 89 48 08 55 53 56 57 41 54 41 56 48 8D A8 98");
        if (launched == gBase + 0x35B83D0 && MH_CreateHook(reinterpret_cast<void *>(launched), reinterpret_cast<LPVOID>(&OnLaunched), reinterpret_cast<void **>(&OnLaunched_original)) == MH_OK) {
            MH_EnableHook(reinterpret_cast<void *>(launched));
        }
        const auto slotSetter = FindPattern("E9 ? ? ? ? 97 CC 42 A1");
        gSetWeaponSlot        = slotSetter == gBase + 0x28283D0 ? reinterpret_cast<SetWeaponSlot_t>(slotSetter) : nullptr;
        Core::Trace("weapon: arrows handler %p (hooked %s), weapon slot setter %p", reinterpret_cast<void *>(launched), OnLaunched_original ? "yes" : "no", reinterpret_cast<void *>(gSetWeaponSlot));
        Core::Trace("weapon: shots handler %p, launch handler %p, remote OnShots %p: %s", reinterpret_cast<void *>(shots), reinterpret_cast<void *>(launch), reinterpret_cast<void *>(play), ok ? "ready" : "NOT ready");
        return ok;
    }

    void SetShooter(uintptr_t agent) {
        gShooter = agent;
    }

    std::string TakeLocalShots() {
        std::lock_guard lock(gShotsMutex);
        std::string out;
        out.swap(gLocalShots);
        return out;
    }

    void QueueRemoteShots(uint64_t playerId, const std::string &entries) {
        std::lock_guard lock(gShotsMutex);
        auto &queue = gRemoteShots[playerId];
        if (queue.size() < 32) {
            queue.push_back(entries);
        }
    }

    void PlayShots(uintptr_t replica, uint64_t playerId) {
        if (!gOnShots) {
            return;
        }
        std::string entries;
        {
            std::lock_guard lock(gShotsMutex);
            const auto it = gRemoteShots.find(playerId);
            if (it == gRemoteShots.end() || it->second.empty()) {
                return;
            }
            entries = std::move(it->second.front());
            it->second.pop_front();
        }
        uintptr_t rw          = 0;
        const uintptr_t hands = InHands(replica, &rw);
        if (!hands) {
            static std::atomic<int> traces {0};
            if (traces.fetch_add(1) < 20) {
                Core::Trace("weapon: shots of player %llu dropped: its character has no weapon in hands", static_cast<unsigned long long>(playerId));
            }
            return;
        }
        alignas(16) uint8_t msg[0x200] {};
        *reinterpret_cast<const char **>(msg + 0x38) = entries.data();
        *reinterpret_cast<uint32_t *>(msg + 0x40)   = static_cast<uint32_t>(entries.size() / kShotEntry);
        std::memcpy(msg + 0x58, reinterpret_cast<const void *>(hands + 0x18), 16);
        const bool ok = CallOnShots(rw, msg);
        static std::atomic<int> traces {0};
        if (traces.fetch_add(1) < 20 || !ok) {
            Core::Trace("weapon: %zu shot(s) of player %llu played: %s (fault at %p)", entries.size() / kShotEntry, static_cast<unsigned long long>(playerId), ok ? "done" : "CRASHED (caught)", ok ? nullptr : gShotFault);
        }
    }
} // namespace AvatarMP::Game
