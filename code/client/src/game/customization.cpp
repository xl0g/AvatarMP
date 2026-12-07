#include <utils/safe_win32.h>

#include "customization.h"

#include "appearance.h"
#include "local_player.h"

#include "core/crash.h"

#include <cstring>
#include <map>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        constexpr uintptr_t kInventory         = 0x210; // agent -> inventory
        constexpr uintptr_t kWornHandles       = 0xA8;  // inventory -> worn item handle per slot
        constexpr uintptr_t kHandleItem        = 0x28;
        constexpr uintptr_t kItemType          = 0x08;
        constexpr uintptr_t kTypeName          = 0x98; // SSO string, long flag at +0xA7
        constexpr uintptr_t kTypeGuid          = 0xC8;
        constexpr uintptr_t kTypeCustomization = 0x1A8;
        constexpr uintptr_t kColorData         = 0x40; // 4 x float3, u16 (0x34 bytes)
        constexpr uintptr_t kRoughnessData     = 0x48; // 4 x float

        struct Original {
            float color[4][3];
            float roughness[4];
            uintptr_t colors      = 0;
            uintptr_t roughnessAt = 0;
        };
        std::mutex gMutex;
        std::map<uintptr_t, Original> gOriginals; // item type -> its colours as the game had them

        struct Located {
            uintptr_t type      = 0;
            uintptr_t colors    = 0;
            uintptr_t roughness = 0;
            char name[96] {};
        };

        // No C++ objects in the __try functions: they cannot unwind them.
        bool LocateType(uintptr_t type, Located *out) {
            __try {
                const uintptr_t data = type ? *reinterpret_cast<const uintptr_t *>(type + kTypeCustomization) : 0;
                if (!data) {
                    return false;
                }
                out->type      = type;
                out->colors    = *reinterpret_cast<const uintptr_t *>(data + kColorData);
                out->roughness = *reinterpret_cast<const uintptr_t *>(data + kRoughnessData);
                const char *name = *reinterpret_cast<const uint8_t *>(type + kTypeName + 0x0F) ? *reinterpret_cast<const char *const *>(type + kTypeName)
                                                                                                 : reinterpret_cast<const char *>(type + kTypeName);
                for (size_t i = 0; i + 1 < sizeof(out->name) && name[i]; ++i) {
                    out->name[i] = name[i];
                }
                return out->colors != 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        uintptr_t WornType(uintptr_t agent, uint32_t slot) {
            __try {
                const uintptr_t inv    = agent ? *reinterpret_cast<const uintptr_t *>(agent + kInventory) : 0;
                const uintptr_t handle = inv ? *reinterpret_cast<const uintptr_t *>(inv + kWornHandles + slot * 8) : 0;
                const uintptr_t item   = handle ? *reinterpret_cast<const uintptr_t *>(handle + kHandleItem) : 0;
                return item ? *reinterpret_cast<const uintptr_t *>(item + kItemType) : 0;
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        bool LocateSlot(uint32_t slot, Located *out) {
            LocalPlayerState local;
            if (slot >= 0x20 || !ReadLocalPlayer(local) || !local.entity) {
                return false;
            }
            return LocateType(WornType(local.entity, slot), out);
        }

        bool Copy(void *to, const void *from, size_t size) {
            __try {
                std::memcpy(to, from, size);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool SameGuid(uintptr_t type, const uint8_t *guid) {
            __try {
                return type && std::memcmp(reinterpret_cast<const void *>(type + kTypeGuid), guid, 16) == 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool Read(const Located &at, SlotColors &out) {
            if (!Copy(out.color, reinterpret_cast<const void *>(at.colors), sizeof(out.color))) {
                return false;
            }
            out.hasRoughness = at.roughness && Copy(out.roughness, reinterpret_cast<const void *>(at.roughness), sizeof(out.roughness));
            return true;
        }

        bool Write(const Located &at, const SlotColors &in) {
            std::lock_guard lock(gMutex);
            if (!gOriginals.count(at.type)) {
                Original original {};
                if (!Copy(original.color, reinterpret_cast<const void *>(at.colors), sizeof(original.color))) {
                    return false;
                }
                if (at.roughness && !Copy(original.roughness, reinterpret_cast<const void *>(at.roughness), sizeof(original.roughness))) {
                    return false;
                }
                original.colors      = at.colors;
                original.roughnessAt = at.roughness;
                gOriginals[at.type]  = original;
            }
            bool ok = Copy(reinterpret_cast<void *>(at.colors), in.color, sizeof(in.color));
            if (ok && in.hasRoughness && at.roughness) {
                ok = Copy(reinterpret_cast<void *>(at.roughness), in.roughness, sizeof(in.roughness));
            }
            return ok;
        }

        void Restore(uintptr_t type) {
            std::lock_guard lock(gMutex);
            const auto it = gOriginals.find(type);
            if (it == gOriginals.end()) {
                return;
            }
            Copy(reinterpret_cast<void *>(it->second.colors), it->second.color, sizeof(it->second.color));
            if (it->second.roughnessAt) {
                Copy(reinterpret_cast<void *>(it->second.roughnessAt), it->second.roughness, sizeof(it->second.roughness));
            }
            gOriginals.erase(it);
        }
    } // namespace

    bool ReadSlotColors(uint32_t slot, SlotColors &out, std::string *item) {
        Located at;
        if (!LocateSlot(slot, &at) || !Read(at, out)) {
            return false;
        }
        if (item) {
            *item = at.name;
        }
        return true;
    }

    bool WriteSlotColors(uint32_t slot, const SlotColors &in) {
        Located at;
        return LocateSlot(slot, &at) && Write(at, in);
    }

    bool ReadItemColors(const uint8_t *guid, SlotColors &out, bool original) {
        Located at;
        if (!LocateType(FindClientItemType(guid), &at)) {
            return false;
        }
        if (original) {
            std::lock_guard lock(gMutex);
            const auto it = gOriginals.find(at.type);
            if (it != gOriginals.end()) {
                std::memcpy(out.color, it->second.color, sizeof(out.color));
                std::memcpy(out.roughness, it->second.roughness, sizeof(out.roughness));
                out.hasRoughness = it->second.roughnessAt != 0;
                return true;
            }
        }
        return Read(at, out);
    }

    bool WriteItemColors(const uint8_t *guid, const SlotColors *in) {
        Located at;
        if (!LocateType(FindClientItemType(guid), &at)) {
            return false;
        }
        if (!in) {
            Restore(at.type);
            return true;
        }
        return Write(at, *in);
    }

    bool ReequipSlot(uintptr_t serverAgent, uint32_t slot) {
        using Equip_t = uint8_t(__fastcall *)(uintptr_t, uintptr_t, uint8_t);
        if (!serverAgent || slot >= 0x20) {
            return false;
        }
        __try {
            const uintptr_t inv    = *reinterpret_cast<const uintptr_t *>(serverAgent + kInventory);
            const uintptr_t handle = inv ? *reinterpret_cast<const uintptr_t *>(inv + kWornHandles + slot * 8) : 0;
            const uintptr_t item   = handle ? *reinterpret_cast<const uintptr_t *>(handle + kHandleItem) : 0;
            if (!item) {
                return false;
            }
            void **vtable = *reinterpret_cast<void ***>(inv);
            reinterpret_cast<Equip_t>(vtable[0x60 / sizeof(void *)])(inv, item, 1); // unequip
            reinterpret_cast<Equip_t>(vtable[0x58 / sizeof(void *)])(inv, item, 1); // equip
            return true;
        }
        __except (AVATARMP_EXCEPT) {
            return false;
        }
    }

    int ReequipWearers(const std::vector<uintptr_t> &serverAgents, const uint8_t *guid) {
        int done = 0;
        for (const uintptr_t agent : serverAgents) {
            for (uint32_t slot = 0x10; slot < 0x20; ++slot) {
                if (SameGuid(WornType(agent, slot), guid) && ReequipSlot(agent, slot)) {
                    ++done;
                }
            }
        }
        return done;
    }

    void RestoreSlotColors() {
        std::vector<uintptr_t> types;
        {
            std::lock_guard lock(gMutex);
            for (const auto &[type, original] : gOriginals) {
                types.push_back(type);
            }
        }
        for (const uintptr_t type : types) {
            Restore(type);
        }
    }
} // namespace AvatarMP::Game
