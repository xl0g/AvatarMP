#include <utils/safe_win32.h>

#include "appearance.h"

#include "patterns.h"
#include "guest_movement.h"

#include "core/project_path.h"
#include "toggles.h"
#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <unordered_map>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;

        using SetIsMale_t                  = void(__fastcall *)(uintptr_t, uint8_t);
        using SetFacialValue_t             = void(__fastcall *)(uintptr_t, const int *, float);
        using GetFacialValue_t             = float(__fastcall *)(uintptr_t, const int *);
        using ProfileFacialWrite_t         = void(__fastcall *)(uintptr_t, const int *, float);
        using FindType_t                   = uintptr_t(__fastcall *)(uintptr_t, const void *);
        using SetNotifications_t           = void(__fastcall *)(uintptr_t, uint8_t);
        using MakeItemInfo_t               = void(__fastcall *)(void *, uintptr_t, const int *);
        using CreateItem_t                 = uintptr_t(__fastcall *)(uintptr_t, const void *);
        using AddCtxInit_t                 = void(__fastcall *)(void *, const int *);
        using AddItem_t                    = uint8_t(__fastcall *)(uintptr_t, uintptr_t, void *);
        using FindInPouch_t                = uintptr_t(__fastcall *)(uintptr_t, const int *, uintptr_t);
        using IsEquipped_t                 = uint8_t(__fastcall *)(uintptr_t, uintptr_t);
        using Equip_t                      = void(__fastcall *)(uintptr_t, uintptr_t, uint8_t);
        using MarkDirty_t                  = void(__fastcall *)(uintptr_t);
        using RemoveItem_t                 = uint8_t(__fastcall *)(uintptr_t, uintptr_t, void *);
        using AssembledOf_t                = uintptr_t(__fastcall *)(uintptr_t);
        using PlainItem_t                  = uintptr_t(__fastcall *)(uintptr_t, const void *);
        using BuildAssembled_t             = uintptr_t(__fastcall *)(uintptr_t, const void *, void *);
        using FindOrCreate_t               = uintptr_t(__fastcall *)(uintptr_t, const int *);

        struct Functions {
            SetIsMale_t setIsMale;
            SetFacialValue_t setFacialValue;
            GetFacialValue_t getFacialValue;
            FindType_t findType;
            SetNotifications_t setNotifications;
            MakeItemInfo_t makeItemInfo;
            CreateItem_t createItem;
            AddCtxInit_t addCtxInit;
            AddItem_t addItem;
            FindInPouch_t findInPouch;
            IsEquipped_t isEquipped;
            MarkDirty_t markDirty;
            RemoveItem_t removeItem;
            AssembledOf_t assembledOf;
            PlainItem_t plainItem;
            BuildAssembled_t buildAssembled;
            FindOrCreate_t findOrCreate;
        };
        Functions gFn {};
        ProfileFacialWrite_t ProfileFacialWrite_original = nullptr;
        bool gResolved = false;
        bool gBodyUsable = false, gItemsUsable = false;

        // SetFacialValue ends by writing into the profile of the player whose character data the
        // agent uses: skipped while we set a face.
        thread_local bool tSuppress = false;
        void __fastcall ProfileFacialWrite(uintptr_t profile, const int *type, float value) {
            if (!tSuppress) {
                ProfileFacialWrite_original(profile, type, value);
            }
        }

        void Resolve() {
            if (gResolved) {
                return;
            }
            gResolved        = true;
            gBase            = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const auto check = [](const char *name, const char *pattern, uintptr_t rva) -> uintptr_t {
                const uintptr_t found = FindPattern(pattern);
                // Hooked by us (inventory_watch.cpp: AddItem, RemoveItem): its first bytes are a jump now,
                // the pattern cannot match; the expected place is it, and calling it runs the hook.
                if (!found && *reinterpret_cast<const uint8_t *>(gBase + rva) == 0xE9) {
                    return gBase + rva;
                }
                if (found != gBase + rva) {
                    Core::Trace("look: %s found at %p, expected %p", name, reinterpret_cast<void *>(found), reinterpret_cast<void *>(gBase + rva));
                    return 0;
                }
                return found;
            };
            gFn.setIsMale      = reinterpret_cast<SetIsMale_t>(check("SetIsMale", "48 89 5C 24 08 57 48 83 EC 20 48 8B 41 58 0F B6", 0xD71D50));
            gFn.setFacialValue = reinterpret_cast<SetFacialValue_t>(check("SetFacialValue", "40 55 57 48 83 EC 38 83 3A 12 48 8B", 0xD710E0));
            gFn.getFacialValue = reinterpret_cast<GetFacialValue_t>(check("GetFacialValue", "48 83 EC 28 48 8B 49 50 48 85 C9 74", 0xCF5AC0));
            const uintptr_t profile = check("profile facial write", "48 89 5C 24 08 57 48 83 EC 30 48 63 02 0F 29 74", 0x10E1430);
            if (profile && MH_CreateHook(reinterpret_cast<void *>(profile), reinterpret_cast<LPVOID>(&ProfileFacialWrite), reinterpret_cast<void **>(&ProfileFacialWrite_original)) == MH_OK) {
                MH_EnableHook(reinterpret_cast<void *>(profile));
            }
            gFn.findType         = reinterpret_cast<FindType_t>(check("item DB lookup", "E9 ? ? ? ? CC CC CC CC CC CC CC CC CC CC CC 48 83 EC 08 44 8B 49 50", 0x23C0650));
            gFn.setNotifications = reinterpret_cast<SetNotifications_t>(check("SetNotificationsEnabled", "4C 8D 49 28 88 91 21 02 00 00 4C 8D", 0xC06120));
            gFn.makeItemInfo     = reinterpret_cast<MakeItemInfo_t>(check("MakeItemInfo", "48 89 11 41 8B 00 89 41 08 33 C0 89", 0x1297700));
            gFn.createItem       = reinterpret_cast<CreateItem_t>(check("CreateItemForAgent", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 40 44 8B 05 ?", 0x14B1630));
            gFn.addCtxInit       = reinterpret_cast<AddCtxInit_t>(check("AddCtxInit", "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9 E8 ? ? ? ? 8B 03 48", 0x1B61C10));
            gFn.addItem          = reinterpret_cast<AddItem_t>(check("AddItem", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B F1 49 8B F8 48 8B CA", 0xA8A810));
            gFn.findInPouch      = reinterpret_cast<FindInPouch_t>(check("find in pouch", "8B 02 49 8B D0 48 8B 4C C1 28 E9 ? ? ? ? CC 48 89 5C 24 08 48 89 6C", 0x28D5760));
            gFn.isEquipped       = reinterpret_cast<IsEquipped_t>(check("is-equipped", "48 8B 42 08 44 8B 80 30 01 00 00 4E", 0x28F6910));
            gFn.markDirty        = reinterpret_cast<MarkDirty_t>(check("MarkDirty", "48 8B 01 C6 41 08 01 48 85 C0 74 13", 0x90A9D0));
            gFn.findOrCreate     = reinterpret_cast<FindOrCreate_t>(check("map find-or-create",
                "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B F1 48 8B FA 48 83 C1 10 E8 ? ? ? ? 48 85 C0 74 13 48 8B 00 48 8B 5C 24 38 48 8B 74 24 40 48 83 C4 20 5F C3 48 8B 05 ? ? ? ? B2 01 48 89 6C 24 30 0F B7 88 D4 00 00 00 E8 ? ? ? ? 48 8B E8 ? ? ? ? AC",
                0xC66CC0));
            gFn.removeItem = reinterpret_cast<RemoveItem_t>(check("RemoveItem",
                "48 89 5C 24 08 48 89 74 24 18 57 48 83 EC 40 49 8B F0 48 8B DA 4C 8B C2 48 8B F9 48 8D 54 24 68 E8 ? ? ? ? 4C 8B 43 08 48 8D 54 24 58 45 33 C9 C6 44 24 20 00 48 8B", 0xACE660));
            gFn.assembledOf = reinterpret_cast<AssembledOf_t>(check("assembled type of a base",
                "48 89 5C 24 08 57 48 83 EC 20 65 48 8B 04 25 58 00 00 00 48 8B F9 8B 15 ? ? ? ? 48 8B 1C D0 B8 EC 0E 00 00 80 3C 18 00 75 05 E8 ? ? ? ? 48 8B 0D ? ? ? ? 4C", 0x28CB040));
            gFn.plainItem      = reinterpret_cast<PlainItem_t>(check("plain item create", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 48 8B F1 48 8B FA 48 8D 4C", 0x12D35F0));
            gFn.buildAssembled = reinterpret_cast<BuildAssembled_t>(check("build assembled item", "48 89 5C 24 08 48 89 6C 24 10 56 57 41 56 48 83 EC 40 48 8B E9 ? ? ?", 0x12D5030));
            gBodyUsable          = gFn.setIsMale && gFn.setFacialValue && gFn.getFacialValue && ProfileFacialWrite_original;
            gItemsUsable = gFn.findType && gFn.setNotifications && gFn.makeItemInfo && gFn.createItem && gFn.addCtxInit && gFn.addItem && gFn.findInPouch && gFn.isEquipped;
            Core::Trace("look: body %s, items %s", gBodyUsable ? "usable" : "NOT usable", gItemsUsable ? "usable" : "NOT usable");
        }

        // The server realm's item database (docs/re/item_catalog.md section 1).
        uintptr_t ItemDatabase() {
            __try {
                const uintptr_t realm = *reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0);
                return realm ? *reinterpret_cast<const uintptr_t *>(realm + 0x218) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        // A 16-byte engine small string (pointer when its last byte is set), copied out safely.
        bool ReadSmallString(uintptr_t at, char *out, size_t size) {
            __try {
                const char *text = *reinterpret_cast<const uint8_t *>(at + 0xF) ? *reinterpret_cast<const char *const *>(at) : reinterpret_cast<const char *>(at);
                size_t i         = 0;
                if (text) {
                    for (; i + 1 < size && text[i]; ++i) {
                        out[i] = (text[i] >= 0x20 && text[i] < 0x7F) ? text[i] : '?';
                    }
                }
                out[i] = 0;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                out[0] = 0;
                return false;
            }
        }

        struct RawType {
            uint8_t guid[16];
            uint32_t kind, pouch, slot, visual;
            uint8_t hidden;
        };

        bool ReadType(uintptr_t database, uint32_t index, uintptr_t *type, RawType *raw) {
            __try {
                const uintptr_t array = *reinterpret_cast<const uintptr_t *>(database + 0x08);
                *type                 = array ? *reinterpret_cast<const uintptr_t *>(array + index * 8) : 0;
                if (!*type) {
                    return false;
                }
                std::memcpy(raw->guid, reinterpret_cast<const void *>(*type + 0xC8), 16);
                raw->kind   = *reinterpret_cast<const uint32_t *>(*type + 0x128);
                raw->pouch  = *reinterpret_cast<const uint32_t *>(*type + 0x12C);
                raw->slot   = *reinterpret_cast<const uint32_t *>(*type + 0x130);
                raw->visual = *reinterpret_cast<const uint32_t *>(*type + 0x134);
                raw->hidden = *reinterpret_cast<const uint8_t *>(*type + 0x13F);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uint32_t TypeCount(uintptr_t database) {
            __try {
                return *reinterpret_cast<const uint32_t *>(database + 0x10);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        std::mutex gCatalogMutex;
        std::vector<CatalogItem> gCatalog;
        std::vector<CatalogItem> gArmory;
        bool gCatalogLoaded = false;

        bool BodyOf(uintptr_t agent, Look *look) {
            __try {
                const uintptr_t s = *reinterpret_cast<const uintptr_t *>(agent + 0x1F8);
                const uintptr_t g = s ? *reinterpret_cast<const uintptr_t *>(s + 0x58) : 0;
                if (!g) {
                    return false;
                }
                look->isMale = *reinterpret_cast<const uint8_t *>(g + 0x60);
                for (int t = 0; t < 18; ++t) {
                    look->facial[t] = gFn.getFacialValue(s, &t);
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool SetBody(uintptr_t agent, const Look *look) {
            __try {
                const uintptr_t s = *reinterpret_cast<const uintptr_t *>(agent + 0x1F8);
                if (!s) {
                    return false;
                }
                gFn.setIsMale(s, look->isMale);
                for (int t = 0; t < 18; ++t) {
                    gFn.setFacialValue(s, &t, look->facial[t]);
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // Makes the item in the agent's inventory unless it is there, and wears it
        // (docs/re/item_catalog.md section 4.3). The inventory's notifications stay off: nothing done
        // to it mirrors into the character data, the profile, quests or the codex.
        // Returns 0 worn, 1 already worn, -1 unknown item, -2 could not be added, -3 crashed.
        // Reasons (docs/re/remote_gear.md): 0x17 (script) is replicated as "item added", which a
        // remote player's replica never gets from the game and crashes on; 0x0B (loadout) is not
        // replicated: observers only see the equip, as for a real player.
        constexpr int kReasonScript  = 0x17;
        constexpr int kReasonLoadout = 0x0B;
        constexpr int kReasonModify  = 0x3D; // crafting bench: modifying worn gear

        int Wear(uintptr_t agent, const uint8_t *guid, uintptr_t *created, int addReason) {
            __try {
                const uintptr_t database = *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0) + 0x218);
                const uintptr_t type     = gFn.findType(database, guid);
                const uintptr_t inv      = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                if (!type || !inv) {
                    return -1;
                }
                gFn.setNotifications(inv, 0);
                const int pouch = *reinterpret_cast<const int *>(type + 0x12C);
                uintptr_t item  = gFn.findInPouch(inv, &pouch, type);
                if (!item) {
                    alignas(16) uint8_t info[0x30] {};
                    alignas(16) uint8_t ctx[0x80] {};
                    const int source = 5, reason = addReason; // as the Script:AgentAddItemToInventory node
                    gFn.makeItemInfo(info, type, &source);
                    item = gFn.createItem(agent, info);
                    if (!item) {
                        return -2;
                    }
                    gFn.addCtxInit(ctx, &reason);
                    if (!gFn.addItem(inv, item, ctx)) {
                        return -2;
                    }
                    *created = item;
                }
                if (gFn.isEquipped(inv, item)) {
                    return 1;
                }
                const auto equip = reinterpret_cast<Equip_t>((*reinterpret_cast<void ***>(inv))[0x58 / sizeof(void *)]);
                equip(inv, item, 1);
                return 0;
            }
            __except (AVATARMP_EXCEPT) {
                return -3;
            }
        }
        // Gear (docs/re/gear_assembly.md section 4): the look of a worn piece is its parts, the base
        // first. The piece in that slot is taken off and out (the gear pouch keeps one per slot), and
        // a new one is assembled from the base, as the game builds one, then worn.
        // Returns 0 worn, -1 unknown or not a base, -2 refused, -3 crashed; *made the new item.
        int WearGearBase(uintptr_t agent, const uint8_t *guid, uintptr_t *made, uintptr_t *removed, bool clone) {
            __try {
                const uintptr_t database = *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0) + 0x218);
                const uintptr_t baseType = gFn.findType(database, guid);
                const uintptr_t asmType  = baseType ? gFn.assembledOf(baseType) : 0;
                const uintptr_t inv      = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                if (!baseType) {
                    return -1;
                }
                if (!asmType || !inv) {
                    return -11; // no assembled type for this base
                }
                gFn.setNotifications(inv, 0);
                const uint32_t slot = *reinterpret_cast<const uint32_t *>(asmType + 0x130);
                if (slot >= 0x10) {
                    return -12;
                }
                const int reason = 0x17, source = 6, gearPouch = 13;
                // 1. the slot freed
                const uintptr_t handle = *reinterpret_cast<const uintptr_t *>(inv + 0xA8 + slot * 8);
                uintptr_t old          = handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
                if (!old) {
                    old = gFn.findInPouch(inv, &gearPouch, asmType);
                }
                const auto unequip = reinterpret_cast<Equip_t>((*reinterpret_cast<void ***>(inv))[0x60 / sizeof(void *)]);
                const auto equip   = reinterpret_cast<Equip_t>((*reinterpret_cast<void ***>(inv))[0x58 / sizeof(void *)]);
                if (old && !clone) {
                    alignas(16) uint8_t ctx[0x80] {};
                    gFn.addCtxInit(ctx, &reason);
                    unequip(inv, old, 1);
                    gFn.removeItem(inv, old, ctx);
                    *removed = old;
                }
                // 2. the base as a part, 3. the assembled item
                const uintptr_t factory = *reinterpret_cast<const uintptr_t *>(
                    *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x96A17A0) + 0x90) + 0x48) + 0x30);
                alignas(16) uint8_t partInfo[0x30] {};
                gFn.makeItemInfo(partInfo, baseType, &source);
                const uintptr_t part = gFn.plainItem(factory, partInfo);
                if (!part) {
                    return -21;
                }
                void *ids[1] {*reinterpret_cast<void *const *>(part + 0x10)};
                struct {
                    void **data;
                    uint32_t count, capacity;
                } list {ids, 1, 1};
                alignas(16) uint8_t info[0x30] {};
                gFn.makeItemInfo(info, asmType, &source);
                const uintptr_t item = gFn.buildAssembled(factory, info, &list);
                if (!item) {
                    return -22;
                }
                alignas(16) uint8_t ctx[0x80] {};
                if (clone && old) {
                    // As the crafting bench modifies worn gear: unequip, swap in the pouch
                    // (ReplaceItem, vtable +0x50: no capacity check, no message), equip.
                    const int modify = kReasonModify;
                    gFn.addCtxInit(ctx, &modify);
                    using Replace_t     = uint8_t(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uint8_t, void *);
                    const auto replace  = reinterpret_cast<Replace_t>((*reinterpret_cast<void ***>(inv))[0x50 / sizeof(void *)]);
                    unequip(inv, old, 1);
                    if (!replace(inv, old, item, 1, ctx)) {
                        equip(inv, old, 1);
                        return -24;
                    }
                    *made = item;
                    equip(inv, item, 1);
                    return 0;
                }
                const int add = clone ? kReasonLoadout : reason;
                gFn.addCtxInit(ctx, &add);
                if (!gFn.addItem(inv, item, ctx)) {
                    return -23; // refused by the gear pouch
                }
                *made = item;
                equip(inv, item, 1);
                return 0;
            }
            __except (AVATARMP_EXCEPT) {
                return -3;
            }
        }

        // Makes an item in the agent's inventory, not worn (weapons, ammo). 0 given, -1 unknown,
        // -2 refused, -3 crashed.
        int Give(uintptr_t agent, const uint8_t *guid) {
            __try {
                const uintptr_t database = *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0) + 0x218);
                const uintptr_t type     = gFn.findType(database, guid);
                const uintptr_t inv      = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                if (!type || !inv) {
                    return -1;
                }
                gFn.setNotifications(inv, 0);
                alignas(16) uint8_t info[0x30] {};
                alignas(16) uint8_t ctx[0x80] {};
                const int source = 5, reason = 0x17;
                gFn.makeItemInfo(info, type, &source);
                const uintptr_t item = gFn.createItem(agent, info);
                if (!item) {
                    return -2;
                }
                gFn.addCtxInit(ctx, &reason);
                return gFn.addItem(inv, item, ctx) ? 0 : -2;
            }
            __except (AVATARMP_EXCEPT) {
                return -3;
            }
        }

        // Takes an item we made back out of the inventory, unless it is worn. True if removed.
        bool TakeBack(uintptr_t agent, uintptr_t item) {
            __try {
                const uintptr_t inv = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                if (!inv || !gFn.removeItem || gFn.isEquipped(inv, item)) {
                    return false;
                }
                alignas(16) uint8_t ctx[0x80] {};
                const int reason = 0x17;
                gFn.addCtxInit(ctx, &reason);
                return gFn.removeItem(inv, item, ctx) != 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // Per character: the items we made for it, and the body it was last given.
        struct Dressed {
            std::vector<uintptr_t> made;
            Look body;
            bool bodySet = false;
        };
        std::unordered_map<uintptr_t, Dressed> gDressed;
        std::mutex gRefusedMutex;
        std::set<std::string> gRefused;

        // An outfit piece: an override in the customization component's overrides block, keyed by
        // the visual slot; the client redraws the gear worn there with it
        // (docs/re/remote_appearance.md section 12). Returns 0 set, 1 already, -1 not usable, -3 crashed.
        int SetOverride(uintptr_t agent, int key, const uint8_t *guid) {
            __try {
                const uintptr_t s         = *reinterpret_cast<const uintptr_t *>(agent + 0x1F8);
                const uintptr_t overrides = s ? *reinterpret_cast<const uintptr_t *>(s + 0x60) : 0;
                if (!overrides || !gFn.findOrCreate || !gFn.markDirty) {
                    return -1;
                }
                const uintptr_t entry = gFn.findOrCreate(overrides + 0x20, &key);
                if (!entry) {
                    return -1;
                }
                if (std::memcmp(reinterpret_cast<const void *>(entry + 0x30), guid, 16) == 0) {
                    return 1;
                }
                std::memcpy(reinterpret_cast<void *>(entry + 0x30), guid, 16);
                *reinterpret_cast<uint8_t *>(entry + 0x28) = 1;
                if (const uintptr_t parent = *reinterpret_cast<const uintptr_t *>(entry + 0x20)) {
                    gFn.markDirty(parent);
                }
                return 0;
            }
            __except (AVATARMP_EXCEPT) {
                return -3;
            }
        }

        // The gear worn with that visual key (type+0x134, equipment slots below 0x10) taken off, not out of the
        // inventory. 0 done, 1 nothing worn there, -1 unusable, -3 crashed.
        int UnequipVisual(uintptr_t agent, uint32_t key) {
            using Unequip_t = uint8_t(__fastcall *)(uintptr_t, uintptr_t, uint8_t);
            __try {
                const uintptr_t inv = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                if (!inv) {
                    return -1;
                }
                for (uint32_t slot = 0; slot < 0x10; ++slot) {
                    const uintptr_t handle = *reinterpret_cast<const uintptr_t *>(inv + 0xA8 + slot * 8);
                    const uintptr_t item   = handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
                    const uintptr_t type   = item ? *reinterpret_cast<const uintptr_t *>(item + 0x08) : 0;
                    if (type && *reinterpret_cast<const uint32_t *>(type + 0x134) == key) {
                        reinterpret_cast<Unequip_t>((*reinterpret_cast<void ***>(inv))[0x60 / sizeof(void *)])(inv, item, 1);
                        return 0;
                    }
                }
                return 1;
            }
            __except (AVATARMP_EXCEPT) {
                return -3;
            }
        }

        // The override of that visual key, if one is set, cleared (a null GUID: the gear's own look).
        // 0 cleared, 1 none set, -1 unusable, -3 crashed.
        int ClearOverride(uintptr_t agent, int key) {
            __try {
                const uintptr_t s         = *reinterpret_cast<const uintptr_t *>(agent + 0x1F8);
                const uintptr_t overrides = s ? *reinterpret_cast<const uintptr_t *>(s + 0x60) : 0;
                if (!overrides || !gFn.findOrCreate || !gFn.markDirty) {
                    return -1;
                }
                const uintptr_t entry = gFn.findOrCreate(overrides + 0x20, &key);
                if (!entry) {
                    return -1;
                }
                const uint64_t *guid = reinterpret_cast<const uint64_t *>(entry + 0x30);
                if (!guid[0] && !guid[1]) {
                    return 1;
                }
                std::memset(reinterpret_cast<void *>(entry + 0x30), 0, 16);
                *reinterpret_cast<uint8_t *>(entry + 0x28) = 1;
                if (const uintptr_t parent = *reinterpret_cast<const uintptr_t *>(entry + 0x20)) {
                    gFn.markDirty(parent);
                }
                return 0;
            }
            __except (AVATARMP_EXCEPT) {
                return -3;
            }
        }

        // "item_customization_player_hair_style_009" -> "hair style".
        std::string FeatureGroup(const std::string &name) {
            const auto at = name.find("player_");
            if (at == std::string::npos) {
                return {};
            }
            std::string rest = name.substr(at + 7);
            while (!rest.empty()) {
                const auto cut = rest.find_last_of('_');
                if (cut == std::string::npos) {
                    break;
                }
                const std::string tail = rest.substr(cut + 1);
                if (tail.empty() || !(std::isdigit(static_cast<unsigned char>(tail[0])) || tail == "vlt" || tail == "rnf" || tail == "tmp")) {
                    break;
                }
                rest.resize(cut);
            }
            for (auto &c : rest) {
                if (c == '_') {
                    c = ' ';
                }
            }
            return rest;
        }
    } // namespace

    namespace {
        using EnsureAmmo_t = void(__fastcall *)(uintptr_t, uintptr_t);
        using GetWallet_t  = int(__fastcall *)(uintptr_t, uintptr_t);
        using SetReserve_t = void(__fastcall *)(uintptr_t, int, uintptr_t);
        using RefillAll_t  = void(__fastcall *)(uintptr_t, int, int, int, float);
        EnsureAmmo_t gEnsureAmmo = nullptr;
        GetWallet_t gGetWallet   = nullptr;
        SetReserve_t gSetReserve = nullptr;
        RefillAll_t gRefillAll   = nullptr;
        bool gAmmoResolved       = false;

        void ResolveAmmo() {
            if (gAmmoResolved) {
                return;
            }
            gAmmoResolved = true;
            const auto ensure = FindPattern("48 89 5C 24 10 48 89 74 24 18 57 48 81 EC B0 00 00 00 48 8B 41 08");
            const auto refill = FindPattern("40 53 48 83 EC 30 F3 0F 10 44 24 60 48 8B D9");
            // The add-N node's calls: GetWallet at +0x0D, SetReserve at +0x1B (rel32 after E8).
            const auto site = FindPattern("48 8B 9B 48 02 00 00 48 8B D6 48 8B CB E8 ? ? ? ? 4C 8B C6 48 8B CB 8D 14 28 E8");
            gEnsureAmmo     = ensure == gBase + 0xEBF4E0 ? reinterpret_cast<EnsureAmmo_t>(ensure) : nullptr;
            gRefillAll      = refill == gBase + 0xF1F5F0 ? reinterpret_cast<RefillAll_t>(refill) : nullptr;
            if (site == gBase + 0xAE9AF7) {
                gGetWallet  = reinterpret_cast<GetWallet_t>(site + 0x12 + *reinterpret_cast<const int32_t *>(site + 0x0E));
                gSetReserve = reinterpret_cast<SetReserve_t>(site + 0x20 + *reinterpret_cast<const int32_t *>(site + 0x1C));
            }
            Core::Trace("look: ammo: ensure %p, wallet %p, set reserve %p, refill all %p", reinterpret_cast<void *>(gEnsureAmmo), reinterpret_cast<void *>(gGetWallet), reinterpret_cast<void *>(gSetReserve), reinterpret_cast<void *>(gRefillAll));
        }

        // One ammo type: owned (its item made if missing), reserve + rounds. -1 unknown, -3 crashed.
        int AddAmmo(uintptr_t agent, const uint8_t *guid, int rounds, int *now) {
            __try {
                const uintptr_t database = *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0) + 0x218);
                const uintptr_t type     = gFn.findType(database, guid);
                const uintptr_t data     = type ? *reinterpret_cast<const uintptr_t *>(type + 0x1A8) : 0;
                const uintptr_t ammo     = *reinterpret_cast<const uintptr_t *>(agent + 0x248);
                const uintptr_t inv      = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                if (!data || !ammo || !inv) {
                    return -1;
                }
                const uintptr_t key = data + 0x18;
                gFn.setNotifications(inv, 0);
                gEnsureAmmo(ammo, key);
                const int current = gGetWallet(ammo, key);
                gSetReserve(ammo, current + rounds, key);
                *now = gGetWallet(ammo, key);
                return 0;
            }
            __except (AVATARMP_EXCEPT) {
                return -3;
            }
        }

        // The wallet's save write is skipped while store+0x20 is set (docs/re/ammo.md section 1).
        bool QuietWallet(uintptr_t agent, uint8_t *was, bool restore) {
            __try {
                const uintptr_t store = *reinterpret_cast<const uintptr_t *>(agent + 0x738);
                if (!store) {
                    return false;
                }
                if (restore) {
                    *reinterpret_cast<uint8_t *>(store + 0x20) = *was;
                }
                else {
                    *was                                       = *reinterpret_cast<const uint8_t *>(store + 0x20);
                    *reinterpret_cast<uint8_t *>(store + 0x20) = 1;
                }
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool CallRefillAll(uintptr_t agent) {
            __try {
                const uintptr_t w = *reinterpret_cast<const uintptr_t *>(agent + 0x250);
                if (!w) {
                    return false;
                }
                gRefillAll(w, 1, 0, 0, 1.0f);
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    std::string RefillAmmo(uintptr_t agent, const std::vector<std::string> &ammoGuids, int rounds) {
        Resolve();
        ResolveAmmo();
        if (!gItemsUsable || !gEnsureAmmo || !gGetWallet || !gSetReserve) {
            return "ammo not usable";
        }
        uint8_t was         = 0;
        const bool quieted  = QuietWallet(agent, &was, false);
        int done = 0, failed = 0, sample = -1;
        for (const auto &guid : ammoGuids) {
            if (guid.size() != 16) {
                continue;
            }
            int now          = 0;
            const int result = AddAmmo(agent, reinterpret_cast<const uint8_t *>(guid.data()), rounds, &now);
            if (result == 0) {
                ++done;
                sample = now;
            }
            else {
                ++failed;
            }
        }
        const bool refilled = gRefillAll && CallRefillAll(agent);
        if (quieted) {
            QuietWallet(agent, &was, true);
        }
        char report[128];
        std::snprintf(report, sizeof(report), "%d ammo types raised (last reserve %d), %d failed, weapons refilled: %s", done, sample, failed, refilled ? "yes" : "no");
        return report;
    }

    namespace {
        // --- Client-only dressing of remote replicas ---
        using GetRegistry_t   = uintptr_t(__fastcall *)(uintptr_t);
        using GetClientRoot_t = uintptr_t(__fastcall *)();
        using FindOrCreate2_t = uintptr_t(__fastcall *)(uintptr_t, const void *);
        using ClearSlot_t     = void(__fastcall *)(uintptr_t, const uint32_t *);
        using Dress_t         = void(__fastcall *)(uintptr_t, uintptr_t, uint8_t);
        FindOrCreate2_t gFindOrCreateItem = nullptr;
        ClearSlot_t gClearSlot            = nullptr;
        Dress_t gDress                    = nullptr;
        bool gDressResolved               = false;

        void ResolveDress() {
            if (gDressResolved) {
                return;
            }
            gDressResolved = true;
            const auto find  = FindPattern("40 57 48 83 EC 50 48 8B 41 50");
            const auto clear = FindPattern("48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B 02 48 8D 79 10 33 DB 48");
            const auto dress = FindPattern("48 85 D2 0F 84 9E 01 00 00 53 57 41");
            gFindOrCreateItem = find == gBase + 0x44270C0 ? reinterpret_cast<FindOrCreate2_t>(find) : nullptr;
            gClearSlot        = clear == gBase + 0x38232e0 ? reinterpret_cast<ClearSlot_t>(clear) : nullptr;
            gDress            = dress == gBase + 0x3737D20 ? reinterpret_cast<Dress_t>(dress) : nullptr;
            Core::Trace("look: client dressing: find-or-create %p, clear slot %p, dress %p", reinterpret_cast<void *>(gFindOrCreateItem), reinterpret_cast<void *>(gClearSlot), reinterpret_cast<void *>(gDress));
        }

        void FillItemDesc(uint8_t *desc, const uint8_t *type, const uint8_t *instance, uint8_t *parts, uint32_t partCount) {
            std::memset(desc, 0, 0xF0);
            *reinterpret_cast<uintptr_t *>(desc + 0x00) = gBase + 0x58DCEC0;
            *reinterpret_cast<uintptr_t *>(desc + 0x68) = gBase + 0x58DCEA8;
            *reinterpret_cast<uintptr_t *>(desc + 0xD0) = gBase + 0x58DCE90;
            if (parts && partCount) {
                *reinterpret_cast<uint8_t **>(desc + 0x38)  = parts;
                *reinterpret_cast<uint32_t *>(desc + 0x40) = partCount;
                *reinterpret_cast<uint32_t *>(desc + 0x44) = partCount | 0x80000000u;
            }
            std::memcpy(desc + 0x80, instance, 16);
            std::memcpy(desc + 0x90, type, 16);
            desc[0xEA] = 1;
        }

        // The client item registry of the replica's world: world = agent vfunc +0x108, registry =
        // 0x1438DC870(world) (docs/re/remote_gear.md; the getter 0x141D76270 takes a component whose
        // +0x08 is the agent, not nothing).
        uintptr_t ClientItem(uintptr_t replica, const uint8_t *desc) {
            __try {
                using World_t            = uintptr_t(__fastcall *)(uintptr_t);
                const auto world         = reinterpret_cast<World_t>((*reinterpret_cast<void ***>(replica))[0x108 / sizeof(void *)])(replica);
                const uintptr_t registry = world ? reinterpret_cast<GetRegistry_t>(gBase + 0x38DC870)(world) : 0;
                return registry ? gFindOrCreateItem(registry, desc) : 0;
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        int DressSlot(uintptr_t replica, uintptr_t item) {
            __try {
                const uintptr_t dresser = *reinterpret_cast<const uintptr_t *>(replica + 0xA88);
                const uintptr_t type    = *reinterpret_cast<const uintptr_t *>(item + 0x08);
                if (!dresser || !type) {
                    return -1;
                }
                const uint32_t slot = *reinterpret_cast<const uint32_t *>(type + 0x130);
                if (slot >= 0x20) {
                    return -1;
                }
                // Worn already: the replica's (client-only) inventory has it in that slot.
                const uintptr_t inv    = *reinterpret_cast<const uintptr_t *>(replica + 0x210);
                const uintptr_t handle = inv ? *reinterpret_cast<const uintptr_t *>(inv + 0xA8 + slot * 8) : 0;
                if (handle && *reinterpret_cast<const uintptr_t *>(handle + 0x28) == item) {
                    return 1;
                }
                // Equipped in the replica's own client inventory, as the game does when a remote
                // player equips something: it dresses it itself and keeps it (a bare dress was
                // undone at once). No server inventory is involved.
                if (inv) {
                    using Equip_t    = void(__fastcall *)(uintptr_t, uintptr_t, uint8_t);
                    const auto equip = reinterpret_cast<Equip_t>((*reinterpret_cast<void ***>(inv))[0x58 / sizeof(void *)]);
                    equip(inv, item, 1);
                    return 0;
                }
                gClearSlot(dresser, &slot);
                gDress(dresser, item, 0);
                return 0;
            }
            __except (AVATARMP_EXCEPT) {
                return -3;
            }
        }

        bool AssembledTypeGuid(const uint8_t *baseGuid, uint8_t *out) {
            __try {
                const uintptr_t database  = *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0) + 0x218);
                const uintptr_t base      = gFn.findType(database, baseGuid);
                const uintptr_t assembled = base ? gFn.assembledOf(base) : 0;
                if (assembled) {
                    std::memcpy(out, reinterpret_cast<const void *>(assembled + 0xC8), 16);
                }
                return assembled != 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        std::unordered_map<uint64_t, std::vector<std::vector<uint8_t>>> gReplicaDescs; // kept alive
    } // namespace

    namespace {
        // Visual override (docs/re/remote_gear.md 5.1): the replica's worn item in a slot drawn with
        // another type's gear graphs (+0x200 male, +0x1F0 female). Nothing in any inventory.
        using SetVisual_t        = void(__fastcall *)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
        SetVisual_t gSetVisual   = nullptr;
        bool gVisualResolved     = false;

        const char *SsoText(uintptr_t sso) {
            return *reinterpret_cast<const uint8_t *>(sso + 0xF) ? *reinterpret_cast<const char *const *>(sso) : reinterpret_cast<const char *>(sso);
        }

        // The worn item already drawn with that graph (compared by text: a copied string has its
        // own buffer, so comparing its bytes always differed and the slot was redone 4 times a
        // second, which crashed the game after a few changes).
        bool SameText(uintptr_t a, uintptr_t b) {
            const char *x = SsoText(a), *y = SsoText(b);
            return x && y && std::strcmp(x, y) == 0;
        }

        bool EmptySso(uintptr_t sso) {
            const uint8_t flag = *reinterpret_cast<const uint8_t *>(sso + 0xF);
            return flag ? !*reinterpret_cast<const char *const *>(sso) || !**reinterpret_cast<const char *const *>(sso) : !*reinterpret_cast<const char *>(sso);
        }

        // -1 nothing to do, 0 applied, 1 already, -3 crashed.
        int OverrideSlot(uintptr_t replica, const uint8_t *guid, bool gear) {
            __try {
                const uintptr_t database = *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0) + 0x218);
                uintptr_t type           = gFn.findType(database, guid);
                if (type && gear) {
                    // The worn piece is the assembled type; the look is the base's graphs.
                    const uintptr_t assembled = gFn.assembledOf(type);
                    const uint32_t slot       = assembled ? *reinterpret_cast<const uint32_t *>(assembled + 0x130) : 0xFFFFFFFF;
                    if (slot >= 0x20) {
                        return -1;
                    }
                    const uintptr_t inv     = *reinterpret_cast<const uintptr_t *>(replica + 0x210);
                    const uintptr_t handle  = inv ? *reinterpret_cast<const uintptr_t *>(inv + 0xA8 + slot * 8) : 0;
                    const uintptr_t worn    = handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
                    if (!worn || *reinterpret_cast<const uint8_t *>(worn + 0x18)) {
                        return -1;
                    }
                    uintptr_t male = type + 0x200, female = type + 0x1F0;
                    if (EmptySso(male) && EmptySso(female)) {
                        return -1;
                    }
                    if (EmptySso(male)) {
                        male = female;
                    }
                    if (EmptySso(female)) {
                        female = male;
                    }
                    if (!EmptySso(worn + 0x190) && SameText(worn + 0x190, male)) {
                        return 1;
                    }
                    const uintptr_t dresser = *reinterpret_cast<const uintptr_t *>(replica + 0xA88);
                    gClearSlot(dresser, &slot);
                    gSetVisual(worn, male, female, gBase + 0x9A8CC78);
                    gDress(dresser, worn, 0);
                    return 0;
                }
                if (!type) {
                    return -1;
                }
                uint32_t slot = *reinterpret_cast<const uint32_t *>(type + 0x130);
                if (slot >= 0x20) {
                    return -1;
                }
                const uintptr_t inv    = *reinterpret_cast<const uintptr_t *>(replica + 0x210);
                const uintptr_t handle = inv ? *reinterpret_cast<const uintptr_t *>(inv + 0xA8 + slot * 8) : 0;
                const uintptr_t worn   = handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
                if (!worn || *reinterpret_cast<const uint8_t *>(worn + 0x18)) {
                    return -1;
                }
                uintptr_t male = type + 0x200, female = type + 0x1F0;
                if (EmptySso(male) && EmptySso(female)) {
                    return -1;
                }
                if (EmptySso(male)) {
                    male = female;
                }
                if (EmptySso(female)) {
                    female = male;
                }
                if (!EmptySso(worn + 0x190) && SameText(worn + 0x190, male)) {
                    return 1;
                }
                const uintptr_t dresser = *reinterpret_cast<const uintptr_t *>(replica + 0xA88);
                gClearSlot(dresser, &slot);
                gSetVisual(worn, male, female, gBase + 0x9A8CC78);
                gDress(dresser, worn, 0);
                return 0;
            }
            __except (AVATARMP_EXCEPT) {
                return -3;
            }
        }
    } // namespace

    std::vector<CatalogItem> GetArmory() {
        std::lock_guard lock(gCatalogMutex);
        return gArmory;
    }

    std::string GiveItems(uintptr_t agent, const std::vector<std::pair<std::string, int>> &items) {
        Resolve();
        if (!gItemsUsable) {
            return "items not usable";
        }
        int given = 0, failed = 0;
        for (const auto &[guid, count] : items) {
            if (guid.size() != 16) {
                continue;
            }
            for (int i = 0; i < count; ++i) {
                const int result = Give(agent, reinterpret_cast<const uint8_t *>(guid.data()));
                if (result == 0) {
                    ++given;
                }
                else {
                    ++failed;
                    Core::Trace("look: giving an item failed (%d)", result);
                    break;
                }
            }
        }
        char report[64];
        std::snprintf(report, sizeof(report), "%d given, %d failed", given, failed);
        return report;
    }

    uintptr_t MakeGearPiece(uintptr_t agent, const uint8_t *baseGuid, uint8_t *iid, int *error) {
        Resolve();
        *error = 0;
        if (!gItemsUsable || !gFn.assembledOf || !gFn.plainItem || !gFn.buildAssembled) {
            *error = -1;
            return 0;
        }
        __try {
            const uintptr_t database = *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0) + 0x218);
            const uintptr_t baseType = gFn.findType(database, baseGuid);
            const uintptr_t asmType  = baseType ? gFn.assembledOf(baseType) : 0;
            const uintptr_t inv      = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
            if (!baseType) {
                *error = -1;
                return 0;
            }
            if (!asmType || !inv) {
                *error = -11;
                return 0;
            }
            gFn.setNotifications(inv, 0);
            const int source = 6;
            const uintptr_t factory = *reinterpret_cast<const uintptr_t *>(
                *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x96A17A0) + 0x90) + 0x48) + 0x30);
            alignas(16) uint8_t partInfo[0x30] {};
            gFn.makeItemInfo(partInfo, baseType, &source);
            const uintptr_t part = gFn.plainItem(factory, partInfo);
            if (!part) {
                *error = -21;
                return 0;
            }
            void *ids[1] {*reinterpret_cast<void *const *>(part + 0x10)};
            struct {
                void **data;
                uint32_t count, capacity;
            } list {ids, 1, 1};
            alignas(16) uint8_t info[0x30] {};
            gFn.makeItemInfo(info, asmType, &source);
            const uintptr_t item = gFn.buildAssembled(factory, info, &list);
            if (!item) {
                *error = -22;
                return 0;
            }
            alignas(16) uint8_t ctx[0x80] {};
            const int add = kReasonLoadout;
            gFn.addCtxInit(ctx, &add);
            if (!gFn.addItem(inv, item, ctx)) {
                *error = -23;
                return 0;
            }
            const uintptr_t id = *reinterpret_cast<const uintptr_t *>(item + 0x10);
            std::memcpy(iid, reinterpret_cast<const void *>(id + 0x18), 16);
            return item;
        }
        __except (AVATARMP_EXCEPT) {
            *error = -3;
            return 0;
        }
    }

    bool WornForGearBase(uintptr_t agent, const uint8_t *baseGuid, uint8_t *iid) {
        Resolve();
        if (!gFn.assembledOf) {
            return false;
        }
        __try {
            const uintptr_t database = *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0) + 0x218);
            const uintptr_t baseType = gFn.findType(database, baseGuid);
            const uintptr_t asmType  = baseType ? gFn.assembledOf(baseType) : 0;
            const uintptr_t inv      = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
            if (!asmType || !inv) {
                return false;
            }
            const uint32_t slot = *reinterpret_cast<const uint32_t *>(asmType + 0x130);
            if (slot >= 0x10) {
                return false;
            }
            const uintptr_t handle = *reinterpret_cast<const uintptr_t *>(inv + 0xA8 + slot * 8);
            const uintptr_t item   = handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
            if (!item) {
                return false;
            }
            std::memcpy(iid, reinterpret_cast<const void *>(*reinterpret_cast<const uintptr_t *>(item + 0x10) + 0x18), 16);
            return true;
        }
        __except (AVATARMP_EXCEPT) {
            return false;
        }
    }

    uintptr_t OwnItem(uintptr_t agent, const uint8_t *typeGuid, uint8_t *iid, bool *worn) {
        Resolve();
        *worn = false;
        if (!gItemsUsable) {
            return 0;
        }
        __try {
            const uintptr_t database = *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0) + 0x218);
            const uintptr_t type     = gFn.findType(database, typeGuid);
            const uintptr_t inv      = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
            if (!type || !inv) {
                return 0;
            }
            gFn.setNotifications(inv, 0);
            const int pouch = *reinterpret_cast<const int *>(type + 0x12C);
            uintptr_t item  = gFn.findInPouch(inv, &pouch, type);
            if (!item) {
                alignas(16) uint8_t info[0x30] {};
                alignas(16) uint8_t ctx[0x80] {};
                const int source = 5, reason = kReasonLoadout;
                gFn.makeItemInfo(info, type, &source);
                item = gFn.createItem(agent, info);
                if (!item) {
                    return 0;
                }
                gFn.addCtxInit(ctx, &reason);
                if (!gFn.addItem(inv, item, ctx)) {
                    return 0;
                }
            }
            *worn = gFn.isEquipped(inv, item) != 0;
            std::memcpy(iid, reinterpret_cast<const void *>(*reinterpret_cast<const uintptr_t *>(item + 0x10) + 0x18), 16);
            return item;
        }
        __except (AVATARMP_EXCEPT) {
            return 0;
        }
    }

    bool IsRefusedItem(const uint8_t *guid) {
        std::lock_guard lock(gRefusedMutex);
        return gRefused.count(std::string(reinterpret_cast<const char *>(guid), 16)) != 0;
    }

    int ReplaceWornGear(uintptr_t agent, const uint8_t *baseGuid) {
        Resolve();
        uintptr_t made = 0, removed = 0;
        return WearGearBase(agent, baseGuid, &made, &removed, true);
    }

    namespace {
        // The vanity-override state (state type 0x1499A2118, remote_appearance.md 3): on our server the
        // customization component's *(S+0x60); on any agent, server or client replica, the same block in
        // its replicated state container. The client's component (another class) does not hold it at
        // +0x60.
        constexpr uintptr_t kOverrideStateDescRva = 0x99A2118;

        uintptr_t ComponentOverrideBlock(uintptr_t agent) {
            __try {
                const uintptr_t s = *reinterpret_cast<const uintptr_t *>(agent + 0x1F8);
                return s ? *reinterpret_cast<const uintptr_t *>(s + 0x60) : 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        int ReadOverrideEntries(uintptr_t block, uint32_t *keys, uint64_t (*guids)[2], int max) {
            if (!block) {
                return -1;
            }
            __try {
                const uintptr_t slots = *reinterpret_cast<const uintptr_t *>(block + 0x30);
                const uint32_t count  = *reinterpret_cast<const uint32_t *>(block + 0x38);
                int n                 = 0;
                for (uint32_t i = 0; i < count && n < max && slots; ++i) {
                    const uintptr_t slot  = slots + i * 0x10;
                    const uintptr_t entry = *reinterpret_cast<const uintptr_t *>(slot + 8);
                    keys[n]               = *reinterpret_cast<const uint32_t *>(slot);
                    guids[n][0]           = entry ? *reinterpret_cast<const uint64_t *>(entry + 0x30) : 0;
                    guids[n][1]           = entry ? *reinterpret_cast<const uint64_t *>(entry + 0x38) : 0;
                    ++n;
                }
                return n;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return -2;
            }
        }

        std::string DescribeOverrides(uintptr_t block) {
            uint32_t keys[32];
            uint64_t guids[32][2];
            const int n = ReadOverrideEntries(block, keys, guids, 32);
            if (n < 0) {
                return n == -1 ? "(none)" : "(UNREADABLE)";
            }
            std::string out;
            for (int i = 0; i < n; ++i) {
                char one[64];
                std::snprintf(one, sizeof(one), "%s%u:%016llX%016llX", i ? " " : "", keys[i], static_cast<unsigned long long>(guids[i][0]), static_cast<unsigned long long>(guids[i][1]));
                out += one;
            }
            return out;
        }

        bool VanityKey(uintptr_t type, uint32_t *key) {
            __try {
                const uintptr_t vanity = *reinterpret_cast<const uintptr_t *>(type + 0x238);
                if (!vanity) {
                    return false;
                }
                *key = *reinterpret_cast<const uint32_t *>(vanity + 0x10);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    std::string ReadOverrides(uintptr_t agent) {
        return DescribeOverrides(ComponentOverrideBlock(agent));
    }

    std::string ReadReplicatedOverrides(uintptr_t agent) {
        return DescribeOverrides(StateBlockOf(agent, kOverrideStateDescRva));
    }

    uint32_t ReplicatedOverrideKeys(uintptr_t agent) {
        uint32_t keys[32];
        uint64_t guids[32][2];
        const int n = ReadOverrideEntries(StateBlockOf(agent, kOverrideStateDescRva), keys, guids, 32);
        uint32_t mask = 0;
        for (int i = 0; i < n; ++i) {
            if (keys[i] < 32 && (guids[i][0] || guids[i][1])) {
                mask |= 1u << keys[i];
            }
        }
        return mask;
    }

    std::string DescribeOverrideBlocks(uintptr_t agent) {
        const uintptr_t component = ComponentOverrideBlock(agent), state = StateBlockOf(agent, kOverrideStateDescRva);
        char line[128];
        std::snprintf(line, sizeof(line), "component +0x60 %p, state block %p (%s)", reinterpret_cast<void *>(component), reinterpret_cast<void *>(state), component == state ? "same" : "DIFFERENT");
        return line;
    }

    std::string OverrideKeysOf(const uint8_t *guid) {
        int ours = -1;
        for (const auto &item : GetCatalog()) {
            if (std::memcmp(item.guid, guid, 16) == 0) {
                ours = item.overrideKey;
                break;
            }
        }
        if (ours < 0) {
            return {};
        }
        uint32_t game = 0;
        const uintptr_t type = FindItemType(guid);
        const bool known     = type && VanityKey(type, &game);
        uint64_t g[2];
        std::memcpy(g, guid, 16);
        char out[96];
        std::snprintf(out, sizeof(out), "%016llX%016llX ours %d game %s%u", static_cast<unsigned long long>(g[0]), static_cast<unsigned long long>(g[1]), ours, known ? "" : "?", game);
        return out;
    }

    bool ReadWorn(uintptr_t agent, uint64_t worn[32][2]) {
        __try {
            const uintptr_t inv = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
            if (!inv) {
                return false;
            }
            for (uint32_t slot = 0; slot < 32; ++slot) {
                worn[slot][0] = worn[slot][1] = 0;
                const uintptr_t handle = *reinterpret_cast<const uintptr_t *>(inv + 0xA8 + slot * 8);
                const uintptr_t item   = handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
                const uintptr_t type   = item ? *reinterpret_cast<const uintptr_t *>(item + 0x08) : 0;
                if (type) {
                    worn[slot][0] = *reinterpret_cast<const uint64_t *>(type + 0xC8);
                    worn[slot][1] = *reinterpret_cast<const uint64_t *>(type + 0xD0);
                }
            }
            return true;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    bool IsItemWorn(uintptr_t agent, uintptr_t item) {
        Resolve();
        if (!gFn.isEquipped || !item) {
            return false;
        }
        __try {
            const uintptr_t inv = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
            return inv && gFn.isEquipped(inv, item) != 0;
        }
        __except (AVATARMP_EXCEPT) {
            return false;
        }
    }

    namespace {
        // Under __try: one item of the type made and added (AddItem: a wallet type's first one is its
        // marker and +1 in the wallet, later ones +1 each). The inventory's notifications are off for
        // the call and set back after.
        bool AddOneOfType(uintptr_t agent, uintptr_t inv, uintptr_t type, int reason) {
            __try {
                alignas(16) uint8_t info[0x30] {};
                alignas(16) uint8_t ctx[0x80] {};
                const int source = 5;
                gFn.makeItemInfo(info, type, &source);
                const uintptr_t item = gFn.createItem(agent, info);
                if (!item) {
                    return false;
                }
                gFn.addCtxInit(ctx, &reason);
                return gFn.addItem(inv, item, ctx) != 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        // 1 removed, 0 none there (or worn: kept), -1 refused or crashed.
        int RemoveOneOfType(uintptr_t inv, uintptr_t type, int reason) {
            __try {
                const int pouch      = *reinterpret_cast<const int *>(type + 0x12C);
                const uintptr_t item = gFn.findInPouch(inv, &pouch, type);
                if (!item || gFn.isEquipped(inv, item)) {
                    return 0;
                }
                alignas(16) uint8_t ctx[0x80] {};
                gFn.addCtxInit(ctx, &reason);
                return gFn.removeItem(inv, item, ctx) ? 1 : -1;
            }
            __except (AVATARMP_EXCEPT) {
                return -1;
            }
        }

        bool NotificationsOf(uintptr_t agent, uintptr_t *inv, uint8_t *was) {
            __try {
                *inv = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
                *was = *inv ? *reinterpret_cast<const uint8_t *>(*inv + 0x221) : 0;
                return *inv != 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    int AddItemsOfType(uintptr_t agent, uintptr_t type, int count, int reason) {
        Resolve();
        uintptr_t inv = 0;
        uint8_t was   = 0;
        if (!gItemsUsable || !type || count <= 0 || !NotificationsOf(agent, &inv, &was)) {
            return -1;
        }
        gFn.setNotifications(inv, 0);
        int added = 0;
        while (added < count && AddOneOfType(agent, inv, type, reason)) {
            ++added;
        }
        gFn.setNotifications(inv, was);
        return added;
    }

    int RemoveItemsOfType(uintptr_t agent, uintptr_t type, int count, int reason) {
        Resolve();
        uintptr_t inv = 0;
        uint8_t was   = 0;
        if (!gItemsUsable || !gFn.removeItem || !type || count <= 0 || !NotificationsOf(agent, &inv, &was)) {
            return -1;
        }
        gFn.setNotifications(inv, 0);
        int removed = 0;
        while (removed < count && RemoveOneOfType(inv, type, reason) == 1) {
            ++removed;
        }
        gFn.setNotifications(inv, was);
        return removed;
    }

    bool HasItemOfType(uintptr_t agent, uintptr_t type) {
        Resolve();
        if (!gFn.findInPouch || !type) {
            return false;
        }
        __try {
            const uintptr_t inv = *reinterpret_cast<const uintptr_t *>(agent + 0x210);
            const int pouch     = *reinterpret_cast<const int *>(type + 0x12C);
            return inv && gFn.findInPouch(inv, &pouch, type) != 0;
        }
        __except (AVATARMP_EXCEPT) {
            return false;
        }
    }

    uint32_t CatalogKind(const uint8_t *guid) {
        for (const auto &item : GetCatalog()) {
            if (std::memcmp(item.guid, guid, 16) == 0) {
                return item.kind;
            }
        }
        return 0;
    }

    bool IsGearBase(const uint8_t *guid) {
        for (const auto &item : GetCatalog()) {
            if (std::memcmp(item.guid, guid, 16) == 0) {
                return item.gearBase;
            }
        }
        return false;
    }

    uintptr_t FindClientItemType(const uint8_t *guid) {
        Resolve();
        if (!gFn.findType) {
            return 0;
        }
        __try {
            const uintptr_t realm = *reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBB8);
            const uintptr_t database = realm ? *reinterpret_cast<const uintptr_t *>(realm + 0x218) : 0;
            return database ? gFn.findType(database, guid) : 0;
        }
        __except (AVATARMP_EXCEPT) {
            return 0;
        }
    }

    uintptr_t FindItemType(const uint8_t *guid) {
        Resolve();
        if (!gFn.findType) {
            return 0;
        }
        __try {
            const uintptr_t database = *reinterpret_cast<const uintptr_t *>(*reinterpret_cast<const uintptr_t *>(gBase + 0x98ADBC0) + 0x218);
            return gFn.findType(database, guid);
        }
        __except (AVATARMP_EXCEPT) {
            return 0;
        }
    }

    std::vector<CatalogItem> GetCatalog() {
        std::lock_guard lock(gCatalogMutex);
        return gCatalog;
    }

    void LoadCatalog() {
        Resolve();
        if (gCatalogLoaded) {
            return;
        }
        const uintptr_t database = ItemDatabase();
        const uint32_t count     = database ? TypeCount(database) : 0;
        if (!count) {
            return;
        }
        gCatalogLoaded = true;
        std::vector<CatalogItem> items, armory;
        const std::string path = Core::gProjectPath + "\\item_catalog.txt";
        FILE *file             = std::fopen(path.c_str(), "w");
        char name[128], uiName[128];
        for (uint32_t i = 0; i < count && i < 200000; ++i) {
            uintptr_t type = 0;
            RawType raw {};
            if (!ReadType(database, i, &type, &raw)) {
                continue;
            }
            ReadSmallString(type + 0x98, name, sizeof(name));
            ReadSmallString(type + 0x28, uiName, sizeof(uiName));
            if (file) {
                uint64_t g[2];
                std::memcpy(g, raw.guid, 16);
                std::fprintf(file, "%016llX%016llX\tkind=%u pouch=%u slot=%u visual=%u hidden=%u\t%s\t%s\n", static_cast<unsigned long long>(g[0]), static_cast<unsigned long long>(g[1]), raw.kind, raw.pouch, raw.slot, raw.visual,
                    raw.hidden, name, uiName);
            }
            // Wearable: customization features (hair, tattoos...) and gear, in a real slot.
            // DLC items are refused unless the DLC is owned: left out.
            if (std::strstr(name, "dlc") || std::strstr(name, "DLC")) {
                continue;
            }
            // Companions' items (item_customization_companion_head_f_default): worn by a player
            // character, its replica is never built on any client, so nobody sees that player
            // (2026-11-21). Left out of the editor and of every look applied.
            if (std::strstr(name, "companion")) {
                continue;
            }
            const bool feature = raw.kind == 11 && raw.slot >= 0x10 && raw.slot < 0x20;
            // Outfit pieces: vanity overrides for the gear's visual slots (head 1, torso 2, arms 3,
            // waist 4, legs 5). Worn gear itself is assembled from bases and parts: not yet.
            int key                 = -1;
            const char *part        = nullptr;
            const std::string named = name;
            if (raw.kind == 12 && named.find("vanitytype_override_") != std::string::npos) {
                static const struct {
                    const char *word;
                    int key;
                    const char *label;
                } kParts[] = {{"_override_head", 1, "Outfit: head"}, {"_override_torso", 2, "Outfit: torso"}, {"_override_arm", 3, "Outfit: arms"}, {"_override_waist", 4, "Outfit: waist"}, {"_override_leg", 5, "Outfit: legs"}};
                for (const auto &candidate : kParts) {
                    if (named.find(candidate.word) != std::string::npos) {
                        key  = candidate.key;
                        part = candidate.label;
                        break;
                    }
                }
            }
            // Gear bases: what a worn piece looks like (Researcher Shirt, Zeswa Rider Cuirass...).
            const std::string shown = uiName;
            bool base               = false;
            // Off: swapping gear froze the game once a remote character existed (its items share the
            // local player's instance ids, the swap takes out items it still uses).
            // On again: characters now have item objects of their own (player_clone.cpp).
            constexpr bool kGearBases = true;
            if (kGearBases && raw.kind == 6 && named.find("gear_base_") != std::string::npos && named.find("devtest") == std::string::npos && !shown.empty() && shown != "INVALID ITEM" && shown.find("PLACEHOLDER") == std::string::npos && shown[0] != '!') {
                static const struct {
                    const char *word;
                    const char *label;
                    uint32_t slot;
                } kGear[] = {{"base_head", "Gear: head", 0x201}, {"base_torso", "Gear: torso", 0x203}, {"base_arm", "Gear: arms", 0x200}, {"base_waist", "Gear: waist", 0x207}, {"base_leg", "Gear: legs", 0x202}};
                for (const auto &candidate : kGear) {
                    if (named.find(candidate.word) != std::string::npos) {
                        base = true;
                        part = candidate.label;
                        key  = -1;
                        CatalogItem item {};
                        std::memcpy(item.guid, raw.guid, 16);
                        item.name     = name;
                        item.uiName   = uiName;
                        item.kind     = raw.kind;
                        item.slot     = candidate.slot;
                        item.gearBase = true;
                        item.group    = part;
                        items.push_back(std::move(item));
                        break;
                    }
                }
            }
            // Weapons, weapon bases and ammo, for the weapons tab.
            const std::string label = uiName;
            const bool usable       = !label.empty() && label != "INVALID ITEM" && label.find("PLACEHOLDER") == std::string::npos && label.find("(CUT)") == std::string::npos && label[0] != '!' && label[0] != '|';
            if (usable && !raw.hidden && ((raw.kind == 2 && raw.pouch == 13 && raw.slot == 4) || (raw.kind == 8 && named.find("weapon_base") != std::string::npos) || raw.kind == 3)) {
                CatalogItem item {};
                std::memcpy(item.guid, raw.guid, 16);
                item.name   = name;
                item.uiName = uiName;
                item.kind   = raw.kind;
                item.slot   = raw.slot;
                item.group  = raw.kind == 3 ? "Ammo" : (raw.kind == 8 ? "Weapon bases" : "Weapons");
                armory.push_back(std::move(item));
            }
            if (!base && (feature || key >= 0) && !raw.hidden) {
                CatalogItem item {};
                std::memcpy(item.guid, raw.guid, 16);
                item.name        = name;
                item.uiName      = uiName;
                item.kind        = raw.kind;
                item.slot        = key >= 0 ? 0x100 + key : raw.slot;
                item.overrideKey = key;
                item.group       = key >= 0 ? part : FeatureGroup(named);
                items.push_back(std::move(item));
            }
        }
        if (file) {
            std::fclose(file);
        }
        Core::Trace("look: catalog of %u item types, %zu wearable, written to %s", count, items.size(), path.c_str());
        std::lock_guard lock(gCatalogMutex);
        gCatalog = std::move(items);
        gArmory  = std::move(armory);
    }

    bool ReadBody(uintptr_t agent, Look &look) {
        Resolve();
        return gBodyUsable && BodyOf(agent, &look);
    }

    namespace {
        // Gear-base editor slots (CatalogItem::slot) and the visual key of the assembled piece they
        // become (item_gear_assembled_*: type+0x134).
        bool ReadU32(uintptr_t address, uint32_t *out) {
            __try {
                *out = *reinterpret_cast<const uint32_t *>(address);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        int VisualKeyOfGearSlot(uint32_t slot) {
            switch (slot) {
            case 0x201: return 1; // head
            case 0x203: return 2; // torso
            case 0x200: return 3; // arms
            case 0x207: return 4; // waist
            case 0x202: return 5; // legs
            default: return 0;
            }
        }
    } // namespace

    namespace {
        void ReadOutfitGuid(uintptr_t agent, uint64_t *outfit) {
            __try {
                const uintptr_t component = *reinterpret_cast<const uintptr_t *>(agent + 0x1F8);
                const uintptr_t state     = component ? *reinterpret_cast<const uintptr_t *>(component + 0x80) : 0;
                // -1 when no outfit is set (read 2026-11-22): only a user-space address is followed.
                if (state > 0x10000 && state < 0x7FFFFFFFFFFFull) {
                    outfit[0] = *reinterpret_cast<const uint64_t *>(state + 0x30);
                    outfit[1] = *reinterpret_cast<const uint64_t *>(state + 0x38);
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
        }
    } // namespace

    std::string DescribeWorn(uintptr_t agent) {
        uint64_t worn[32][2] {};
        if (!agent || !ReadWorn(agent, worn)) {
            return "(unreadable)";
        }
        std::string out;
        for (int slot = 0; slot < 32; ++slot) {
            if (!worn[slot][0] && !worn[slot][1]) {
                continue;
            }
            uint8_t guid[16];
            std::memcpy(guid, worn[slot], 16);
            const uintptr_t type = FindItemType(guid);
            char name[96] {"?"};
            uint32_t visual = 0;
            if (type) {
                ReadSmallString(type + 0x98, name, sizeof(name));
                ReadU32(type + 0x134, &visual);
            }
            char one[160];
            std::snprintf(one, sizeof(one), "%s%02X:%s%s", out.empty() ? "" : " ", slot, name, visual ? (" (vis " + std::to_string(visual) + ")").c_str() : "");
            out += one;
        }
        // The outfit (a whole set: *(S+0x80)+0x30/+0x38, remote_appearance.md 4), on server agents.
        uint64_t outfit[2] {};
        ReadOutfitGuid(agent, outfit);
        if (outfit[0] || outfit[1]) {
            uint8_t guid[16];
            std::memcpy(guid, outfit, 16);
            const uintptr_t type = FindItemType(guid);
            char name[96] {"?"};
            if (type) {
                ReadSmallString(type + 0x98, name, sizeof(name));
            }
            out += std::string("; outfit ") + name;
        }
        return out;
    }

    Look BackOverrides(const Look &look) {
        const auto catalog = GetCatalog();
        if (catalog.empty()) {
            return look;
        }
        bool overridden[6] {}, backed[6] {};
        for (uint8_t i = 0; i < look.itemCount && i < Look::kMaxItems; ++i) {
            for (const auto &item : catalog) {
                if (std::memcmp(item.guid, look.items[i], 16) != 0) {
                    continue;
                }
                if (item.overrideKey >= 1 && item.overrideKey <= 5) {
                    overridden[item.overrideKey] = true;
                }
                if (item.gearBase) {
                    backed[VisualKeyOfGearSlot(item.slot)] = true;
                }
                break;
            }
        }
        Look out = look;
        for (int key = 1; key <= 5; ++key) {
            if (!overridden[key] || backed[key] || out.itemCount >= Look::kMaxItems) {
                continue;
            }
            // The first gear base of that slot by name: drawn under the outfit piece, never seen.
            const CatalogItem *pick = nullptr;
            for (const auto &item : catalog) {
                if (item.gearBase && VisualKeyOfGearSlot(item.slot) == key && (!pick || item.name < pick->name)) {
                    pick = &item;
                }
            }
            if (!pick) {
                continue;
            }
            std::memcpy(out.items[out.itemCount++], pick->guid, 16);
            static uint32_t traced = 0;
            if (traced < 20) {
                ++traced;
                Core::Trace("look: outfit key %d has no gear worn under it: %s added (an outfit piece is drawn only over worn gear of its slot)", key, pick->name.c_str());
            }
        }
        return out;
    }

    uint32_t WornVisualKeys(uintptr_t agent) {
        uint64_t worn[32][2] {};
        if (!ReadWorn(agent, worn)) {
            return 0;
        }
        uint32_t keys = 0;
        for (int slot = 0; slot < 32; ++slot) {
            if (!worn[slot][0] && !worn[slot][1]) {
                continue;
            }
            uint8_t guid[16];
            std::memcpy(guid, worn[slot], 16);
            const uintptr_t type = FindItemType(guid);
            uint32_t visual      = 0;
            if (type && ReadU32(type + 0x134, &visual) && visual > 0 && visual < 32) {
                keys |= 1u << visual;
            }
        }
        return keys;
    }

    std::string ApplyLook(uintptr_t agent, const Look &look, bool remote, bool clone, bool items) {
        Core::Crumb("look apply", agent, (remote ? 1 : 0) | (clone ? 2 : 0) | (items ? 4 : 0));
        Resolve();
        std::string report;
        Dressed &dressed = gDressed[agent];
        const bool sameBody = dressed.bodySet && dressed.body.isMale == look.isMale && std::memcmp(dressed.body.facial, look.facial, sizeof(look.facial)) == 0;
        if (gBodyUsable && !sameBody && (!clone || gToggleLooks.load())) {
            if (clone) {
                Core::Trace("look: character %p: body...", reinterpret_cast<void *>(agent));
            }
            tSuppress     = true;
            const bool ok = SetBody(agent, &look);
            tSuppress     = false;
            if (clone) {
                Core::Trace("look: character %p: body done", reinterpret_cast<void *>(agent));
            }
            report        = ok ? "body set" : "body CRASHED (caught)";
            dressed.body    = look;
            dressed.bodySet = ok;
        }
        else {
            report = "body unchanged";
        }
        if (!gItemsUsable) {
            return report + ", items not usable";
        }
        int worn = 0, already = 0, failed = 0;
        const auto catalog = GetCatalog();
        for (uint8_t i = 0; i < look.itemCount && i < Look::kMaxItems; ++i) {
            const char *name = "?";
            uint32_t kind = 0, slot = 0;
            for (const auto &item : catalog) {
                if (std::memcmp(item.guid, look.items[i], 16) == 0) {
                    name = item.name.c_str();
                    kind = item.kind;
                    slot = item.slot;
                    break;
                }
            }
            int overrideKey = -1;
            bool gearBase   = false;
            for (const auto &item : catalog) {
                if (std::memcmp(item.guid, look.items[i], 16) == 0) {
                    overrideKey = item.overrideKey;
                    gearBase    = item.gearBase;
                    break;
                }
            }
            // Only what the editor offers now (an older look may name items since taken out).
            if (std::strcmp(name, "?") == 0) {
                ++failed;
                continue;
            }
            Core::Trace("look: agent %p wears %s (kind %u, slot %u%s)...", reinterpret_cast<void *>(agent), name, kind, slot, overrideKey >= 0 ? ", outfit" : (gearBase ? ", gear base" : ""));
            uintptr_t created = 0, removedOld = 0;
            // On remote characters, each kind behind its F8 switch.
            // Items (gear, features) only while allowed: made on a character already shown, the
            // other player's game died at once (2026-11-19). Outfit pieces restyle the gear worn.
            if (clone && !items && overrideKey < 0) {
                continue;
            }
            if (clone && ((overrideKey >= 0 && !gToggleLooks.load()) || (gearBase && !gToggleGear.load()) || (overrideKey < 0 && !gearBase && !gToggleFeatures.load()))) {
                continue;
            }
            const int result  = overrideKey >= 0 ? SetOverride(agent, overrideKey, look.items[i])
                                : (remote ? -4 : (gearBase ? WearGearBase(agent, look.items[i], &created, &removedOld, clone) : Wear(agent, look.items[i], &created, clone ? kReasonLoadout : kReasonScript)));
            if (removedOld) {
                // Gone from the game: never touched again.
                dressed.made.erase(std::remove(dressed.made.begin(), dressed.made.end(), removedOld), dressed.made.end());
            }
            if (created) {
                dressed.made.push_back(created);
            }
            if (result == 0) {
                ++worn;
            }
            else if (result == 1) {
                ++already;
            }
            else {
                ++failed;
                uint64_t g[2];
                std::memcpy(g, look.items[i], 16);
                if (!clone && (result == -2 || result == -23)) {
                    std::lock_guard lock(gRefusedMutex);
                    gRefused.insert(std::string(reinterpret_cast<const char *>(look.items[i]), 16));
                }
                Core::Trace("look: item %s %016llX%016llX not worn (%d)", name, static_cast<unsigned long long>(g[0]), static_cast<unsigned long long>(g[1]), result);
            }
        }
        // Outfit pieces and gear the look no longer has come off (the creator's "None"): the override of each
        // visual key without a piece cleared, the gear of each key without a gear base taken off.
        int cleared = 0;
        if (!remote) {
            bool overridden[6] {}, backed[6] {};
            for (uint8_t i = 0; i < look.itemCount && i < Look::kMaxItems; ++i) {
                for (const auto &item : catalog) {
                    if (std::memcmp(item.guid, look.items[i], 16) == 0) {
                        if (item.overrideKey >= 1 && item.overrideKey <= 5) {
                            overridden[item.overrideKey] = true;
                        }
                        if (item.gearBase) {
                            backed[VisualKeyOfGearSlot(item.slot)] = true;
                        }
                        break;
                    }
                }
            }
            for (int key = 1; key <= 5; ++key) {
                if (!overridden[key] && (!clone || gToggleLooks.load()) && ClearOverride(agent, key) == 0) {
                    ++cleared;
                }
                if (!backed[key] && !overridden[key] && (!clone || gToggleGear.load()) && UnequipVisual(agent, static_cast<uint32_t>(key)) == 0) {
                    ++cleared;
                }
            }
        }
        // What we made earlier and is no longer worn goes: the inventory does not grow with every look.
        int removed = 0;
        // Off: taking items back out froze the game shortly after, with a remote character around
        // (2026-11-16). Items stay; one already made is found and worn again rather than made anew.
        constexpr bool kTakeBack = false;
        for (auto it = dressed.made.begin(); kTakeBack && !remote && it != dressed.made.end();) {
            if (TakeBack(agent, *it)) {
                ++removed;
                it = dressed.made.erase(it);
            }
            else {
                ++it;
            }
        }
        char counts[128];
        std::snprintf(counts, sizeof(counts), ", %d items worn, %d already, %d failed, %d taken off, %d taken back", worn, already, failed, cleared, removed);
        return report + counts;
    }

    void ForgetDressed(uintptr_t agent) {
        gDressed.erase(agent);
    }
} // namespace AvatarMP::Game
