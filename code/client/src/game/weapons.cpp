#include <utils/safe_win32.h>

#include "weapons.h"

#include "patterns.h"

#include "core/trace.h"

#include <cstring>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace AvatarMP::Game {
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
            gOnWeaponState      = handler == gBase + 0x3C92620 ? reinterpret_cast<OnWeaponState_t>(handler) : nullptr;
            Core::Trace("weapon: remote OnWeaponState at %p (expected %p)", reinterpret_cast<void *>(handler), reinterpret_cast<void *>(gBase + 0x3C92620));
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
                const uintptr_t parts = *reinterpret_cast<const uintptr_t *>(desc + 0x38);
                uint32_t count        = *reinterpret_cast<const uint32_t *>(desc + 0x40) & 0x7FFFFFFF;
                if (count > Weapon::kMaxParts) {
                    count = Weapon::kMaxParts;
                }
                out->partCount = static_cast<uint8_t>(parts ? count : 0);
                for (uint32_t i = 0; i < out->partCount; ++i) {
                    std::memcpy(out->parts[i], reinterpret_cast<const void *>(parts + i * kDescSize + 0x90), 16);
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
        void FillDesc(uint8_t *desc, const uint8_t *type, const uint8_t *instance, uint8_t *parts, uint32_t partCount) {
            std::memset(desc, 0, kDescSize);
            *reinterpret_cast<uintptr_t *>(desc + 0x00) = gBase + kDescVtableRva;
            *reinterpret_cast<uintptr_t *>(desc + 0x68) = gBase + kDescSubVtableRva;
            *reinterpret_cast<uintptr_t *>(desc + 0xD0) = gBase + kDescAmmoVtableRva;
            if (parts && partCount) {
                *reinterpret_cast<uint8_t **>(desc + 0x38)  = parts;
                *reinterpret_cast<uint32_t *>(desc + 0x40) = partCount;
                *reinterpret_cast<uint32_t *>(desc + 0x44) = partCount | 0x80000000u;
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
        };
        std::mutex gMutex;
        std::unordered_map<uint64_t, std::unique_ptr<Shown>> gShown;

        bool CallOnWeaponState(uintptr_t rw, void *block) {
            __try {
                gOnWeaponState(rw, block);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The replica's weapon component, and whether its loadout still holds our weapon.
        uintptr_t RemoteWeapon(uintptr_t replica, const uint8_t *instance, bool *holds) {
            __try {
                const uintptr_t rw = *reinterpret_cast<const uintptr_t *>(replica + 0x250);
                if (!rw || *reinterpret_cast<const uintptr_t *>(rw) != gBase + kRemoteWeaponVtableRva) {
                    return 0;
                }
                const uintptr_t loadout = *reinterpret_cast<const uintptr_t *>(rw + 0x3E88);
                const uintptr_t handle  = loadout ? *reinterpret_cast<const uintptr_t *>(loadout + 0x10) : 0;
                *holds                  = handle && std::memcmp(reinterpret_cast<const void *>(handle + 0x18), instance, 16) == 0;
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
        bool holds          = false;
        const uintptr_t rw  = RemoteWeapon(replica, instance, &holds);
        const ULONGLONG now = GetTickCount64();
        if (!rw || (shown->weapon == weapon && holds) || now - shown->at < 500) {
            return;
        }
        shown->at = now;
        for (uint8_t i = 0; i < weapon.partCount && i < Weapon::kMaxParts; ++i) {
            uint8_t partInstance[16];
            std::memcpy(partInstance, instance, 16);
            partInstance[15] ^= static_cast<uint8_t>(0x40 + i);
            FillDesc(shown->parts[i], weapon.parts[i], partInstance, nullptr, 0);
        }
        std::memset(shown->block, 0, kBlockSize);
        FillDesc(shown->block + 0x30, weapon.type, instance, weapon.partCount ? &shown->parts[0][0] : nullptr, weapon.partCount);
        shown->block[0x230] = weapon.loadout;
        shown->block[0x248] = weapon.inHand;
        const bool ok       = CallOnWeaponState(rw, shown->block);
        shown->weapon       = weapon;
        std::memcpy(shown->instance, instance, 16);
        uint64_t g[2];
        std::memcpy(g, weapon.type, 16);
        Core::Trace("weapon: replica %p of player %llu given weapon %016llX%016llX (%u parts, in hand %u): %s", reinterpret_cast<void *>(replica), static_cast<unsigned long long>(playerId), static_cast<unsigned long long>(g[0]),
            static_cast<unsigned long long>(g[1]), weapon.partCount, weapon.inHand, ok ? "done" : "CRASHED (caught)");
    }
} // namespace AvatarMP::Game
