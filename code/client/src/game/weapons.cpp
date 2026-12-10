#include <utils/safe_win32.h>

#include "weapons.h"

#include "appearance.h"
#include "patterns.h"
#include "remote_checks.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <atomic>
#include <cmath>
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
        // Another player's weapon as their client sent it (security_audit_2026-12-10.md C2): never more
        // parts than the descriptions we hold (the count goes into the game's description), and only
        // item types this game knows.
        const uint32_t parts = std::min<uint32_t>(weapon.partCount, Weapon::kMaxParts);
        bool known           = FindClientItemType(weapon.type) != 0;
        for (uint32_t i = 0; i < parts && known; ++i) {
            known = FindClientItemType(weapon.parts[i]) != 0;
        }
        if (!known) {
            static std::atomic<int> traces {0};
            if (traces.fetch_add(1) < 20) {
                Core::Trace("weapon: player %llu's weapon not given: an item type this game does not know", static_cast<unsigned long long>(playerId));
            }
            return;
        }
        for (uint32_t i = 0; i < parts; ++i) {
            uint8_t partInstance[16];
            std::memcpy(partInstance, instance, 16);
            partInstance[15] ^= static_cast<uint8_t>(0x40 + i);
            FillDesc(shown->parts[i], weapon.parts[i], partInstance, nullptr, 0, &weapon.partItems[i]);
        }
        std::memset(shown->block, 0, kBlockSize);
        FillDesc(shown->block + 0x30, weapon.type, instance, parts ? &shown->parts[0][0] : nullptr, parts, &weapon.item);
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
        // Shot entries or arrow records played from one message of another player, at most.
        constexpr size_t kMaxRemoteEntries = 16;
        // The vtables of a shot entry's two objects (BuildShot).
        constexpr uintptr_t kShotReferenceVtableRva   = 0x5F6C7E8;
        constexpr uintptr_t kShotRealizationVtableRva = 0x58DC7D8;
        std::atomic<uintptr_t> gLocalShotReferenceVtable {0}, gLocalShotRealizationVtable {0};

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
                // The vtables of this game's own entries: accepted in remote ones (BuildShot), traced once.
                if (!gLocalShotReferenceVtable.load()) {
                    uintptr_t reference = 0, realization = 0;
                    std::memcpy(&reference, reinterpret_cast<const void *>(entries + 0x60), 8);
                    std::memcpy(&realization, reinterpret_cast<const void *>(entries + 0xF0), 8);
                    const bool inModule = reference > gBase && reference < gBase + 0x10000000 && realization > gBase && realization < gBase + 0x10000000;
                    Core::Trace("weapon: our shot entries' vtables: afop.exe+%llx / +%llx (expected +%llx / +%llx)%s", static_cast<unsigned long long>(reference - gBase),
                        static_cast<unsigned long long>(realization - gBase), static_cast<unsigned long long>(kShotReferenceVtableRva), static_cast<unsigned long long>(kShotRealizationVtableRva),
                        inModule ? "" : ": not in the game's image, not kept");
                    if (inModule) {
                        gLocalShotRealizationVtable = realization;
                        gLocalShotReferenceVtable   = reference;
                    }
                }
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

        // A remote shot entry rebuilt here (security_audit_2026-12-10.md C3): only the fields the remote
        // handler 0x143C928C0 reads (docs/re/weapons.md section 4, checked in its code), each checked,
        // into a zeroed entry. Pointers never cross: the two objects of the entry get this game's own
        // vtables, and the hit-entity reference stays empty, as the sender sends it.
        //   +0x08..+0x10  origin, relative to the shooter's position     finite, within 1 km
        //   +0x14..+0x1C  end, relative to the hit entity (if +0x55)    finite, within 1 km
        //   +0x20..+0x28  end point in the world                         in the world
        //   +0x50         float                                          finite
        //   +0x54..+0x58  flags (+0x55 end relative, +0x57 skip)         bytes, 0 or 1
        //   +0x60         hit-entity reference (vtable; +0x68..+0x78 the entity, kept empty)
        //   +0xC0..+0xDF  two GUIDs (ammo and effect types)              looked up by the game
        //   +0xF0         damage realization type (vtable 0x1458DC7D8, +0xF8 its id: a lookup key)
        //   +0x108        int (meaning not known: copied as it is, a plain value)
        // The reference's vtable is taken to be the entity reference's (0x145F6C7E8, the arrows'
        // shooter reference, read by the same 0x1428E33C0); the values our own shots carry are
        // traced once (CopyShots) and accepted too.
        bool ShotVtable(uint64_t value, uintptr_t rva, const std::atomic<uintptr_t> &local) {
            return value == gBase + rva || (local.load() && value == local.load());
        }

        bool BuildShot(const uint8_t *remote, uint8_t *entry) {
            std::memset(entry, 0, kShotEntry);
            float origin[3], relative[3], end[3], f50 = 0;
            std::memcpy(origin, remote + 0x08, 12);
            std::memcpy(relative, remote + 0x14, 12);
            std::memcpy(end, remote + 0x20, 12);
            std::memcpy(&f50, remote + 0x50, 4);
            if (!RemoteChecks::Within(origin, 3, 1000.0f) || !RemoteChecks::Within(relative, 3, 1000.0f) || !RemoteChecks::InWorld(end) || !std::isfinite(f50)) {
                return false;
            }
            uint64_t reference = 0, realization = 0;
            std::memcpy(&reference, remote + 0x60, 8);
            std::memcpy(&realization, remote + 0xF0, 8);
            if (!ShotVtable(reference, kShotReferenceVtableRva, gLocalShotReferenceVtable) || !ShotVtable(realization, kShotRealizationVtableRva, gLocalShotRealizationVtable)) {
                static std::atomic<int> traces {0};
                if (traces.fetch_add(1) < 10) {
                    Core::Trace("weapon: remote shot dropped: its objects' vtables afop.exe+%llx / +%llx are not the ones expected (+%llx / +%llx)", static_cast<unsigned long long>(reference - gBase),
                        static_cast<unsigned long long>(realization - gBase), static_cast<unsigned long long>(kShotReferenceVtableRva), static_cast<unsigned long long>(kShotRealizationVtableRva));
                }
                return false;
            }
            std::memcpy(entry + 0x08, origin, 12);
            std::memcpy(entry + 0x14, relative, 12);
            std::memcpy(entry + 0x20, end, 12);
            std::memcpy(entry + 0x50, &f50, 4);
            for (size_t i = 0x54; i <= 0x58; ++i) {
                entry[i] = remote[i] ? 1 : 0;
            }
            std::memcpy(entry + 0x60, &reference, 8);
            std::memcpy(entry + 0xC0, remote + 0xC0, 32);
            std::memcpy(entry + 0xF0, &realization, 8);
            std::memcpy(entry + 0xF8, remote + 0xF8, 4);
            std::memcpy(entry + 0x108, remote + 0x108, 4);
            return true;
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

        // A remote arrow's launch record rebuilt here (security_audit_2026-12-10.md C3), from the game's
        // own constructor's values (0x142852DD0: vtables, null GUIDs 0x149A832E8, +0xB8 = 0x10000, +0xC8 =
        // 0xFF, +0xCC = -1), with only the fields of docs/re/arrows.md section 1 copied, each checked:
        //   +0x10..+0x20  shooter: the replica's GUID (never the sender's)
        //   +0x28         target: none (zeros, as before), +0xB8 = 0
        //   +0x38 / +0x48 weapon and ammo item-type GUIDs           looked up by the game
        //   +0x58         "relative to" entity GUID                  looked up by the game
        //   +0x68..+0xAB  17 floats: launch position (in the world), direction, the optional and the
        //                 plain vec3s, the offset, +0xA4, the charge  all finite, |v| <= 100 km
        //   +0xB0         launch time (u64, plain)
        //   +0xB9..+0xBC  bytes (+0xBA has weapon)                   taken as flags: 0 or 1
        //   +0xC0, +0xC4, +0xC8, +0xCC  ints and the fire-profile id (meanings partly unknown: plain
        //                 values, looked up by the game, copied as they are)
        constexpr uintptr_t kNullGuidRva = 0x9A832E8;

        bool ReadNullGuid(uint8_t *guid) {
            __try {
                std::memcpy(guid, reinterpret_cast<const void *>(gBase + kNullGuidRva), 16);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool BuildArrow(const uint8_t *remote, const uint64_t *shooter, const uint8_t *nullGuid, uint8_t *record) {
            float values[17];
            std::memcpy(values, remote + 0x68, sizeof(values));
            if (!RemoteChecks::InWorld(values) || !RemoteChecks::Within(values, std::size(values), RemoteChecks::kWorldExtent)) {
                return false;
            }
            std::memset(record, 0, kArrowRecord);
            *reinterpret_cast<uintptr_t *>(record + 0x00) = gBase + 0x5F6C800;
            *reinterpret_cast<uintptr_t *>(record + 0x08) = gBase + 0x5F6C7E8;
            for (const size_t at : {0x28, 0x38, 0x48, 0x58}) {
                std::memcpy(record + at, nullGuid, 16);
            }
            std::memcpy(record + 0x10, shooter, 16);
            std::memset(record + 0x28, 0, 16); // no target
            std::memcpy(record + 0x38, remote + 0x38, 16);
            std::memcpy(record + 0x48, remote + 0x48, 16);
            std::memcpy(record + 0x58, remote + 0x58, 16);
            std::memcpy(record + 0x68, values, sizeof(values));
            std::memcpy(record + 0xB0, remote + 0xB0, 8);
            for (size_t at = 0xB9; at <= 0xBC; ++at) {
                record[at] = remote[at] ? 1 : 0;
            }
            std::memcpy(record + 0xC0, remote + 0xC0, 8);
            record[0xC8] = remote[0xC8];
            std::memcpy(record + 0xCC, remote + 0xCC, 4);
            return true;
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
        // Whole records, at most kMaxRemoteEntries a message (C3).
        const size_t count = std::min(records.size() / kArrowRecord, kMaxRemoteEntries);
        if (!count) {
            return;
        }
        std::lock_guard lock(gShotsMutex);
        auto &queue = gRemoteArrows[playerId];
        if (queue.size() < 32) {
            queue.push_back(records.substr(0, count * kArrowRecord));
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
            uint8_t nullGuid[16] {};
            if (!ReadNullGuid(nullGuid)) {
                continue;
            }
            const bool ready = ReadySlot(replica);
            // Rebuilt here, field by field (BuildArrow): what the sender sent never reaches the game as it is.
            alignas(16) uint8_t built[kMaxRemoteEntries][kArrowRecord];
            size_t count = 0;
            for (size_t i = 0; i < records.size() / kArrowRecord && count < kMaxRemoteEntries; ++i) {
                count += BuildArrow(reinterpret_cast<const uint8_t *>(records.data()) + i * kArrowRecord, shooter, nullGuid, built[count]) ? 1 : 0;
            }
            if (!count) {
                continue;
            }
            static std::atomic<int> diagnosed {0};
            if (diagnosed.fetch_add(1) < 10) {
                uintptr_t found = 0;
                int compatible  = -2;
                const bool ok   = Diagnose(context, built[0], replica, &found, &compatible);
                Core::Trace("weapon: arrow check: shooter found %p (replica %p)%s, weapon matches %d", reinterpret_cast<void *>(found), reinterpret_cast<void *>(replica), ok ? "" : " CRASHED", compatible);
            }
            alignas(16) uint8_t msg[0x100] {};
            *reinterpret_cast<uint8_t **>(msg + 0x28) = &built[0][0];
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
        // Whole entries, at most kMaxRemoteEntries a message (C3).
        const size_t count = std::min(entries.size() / kShotEntry, kMaxRemoteEntries);
        if (!count) {
            return;
        }
        std::lock_guard lock(gShotsMutex);
        auto &queue = gRemoteShots[playerId];
        if (queue.size() < 32) {
            queue.push_back(entries.substr(0, count * kShotEntry));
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
        // Rebuilt here, field by field (BuildShot): what the sender sent never reaches the game as it is.
        alignas(16) uint8_t built[kMaxRemoteEntries][kShotEntry];
        uint32_t count = 0;
        for (size_t i = 0; i < entries.size() / kShotEntry && count < kMaxRemoteEntries; ++i) {
            count += BuildShot(reinterpret_cast<const uint8_t *>(entries.data()) + i * kShotEntry, built[count]) ? 1 : 0;
        }
        if (!count) {
            return;
        }
        alignas(16) uint8_t msg[0x200] {};
        *reinterpret_cast<uint8_t **>(msg + 0x38) = &built[0][0];
        *reinterpret_cast<uint32_t *>(msg + 0x40) = count;
        std::memcpy(msg + 0x58, reinterpret_cast<const void *>(hands + 0x18), 16);
        const bool ok = CallOnShots(rw, msg);
        static std::atomic<int> traces {0};
        if (traces.fetch_add(1) < 20 || !ok) {
            Core::Trace("weapon: %u of %zu shot(s) of player %llu played: %s (fault at %p)", count, entries.size() / kShotEntry, static_cast<unsigned long long>(playerId), ok ? "done" : "CRASHED (caught)", ok ? nullptr : gShotFault);
        }
    }
} // namespace AvatarMP::Game
