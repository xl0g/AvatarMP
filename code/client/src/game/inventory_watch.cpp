#include <utils/safe_win32.h>

#include "inventory_watch.h"

#include "patterns.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>

namespace AvatarMP::Game {
    namespace {
        // AddItem(inventory, item, context) 0x140A8A7F0; context +0x58 = reason (item_catalog.md 2.3).
        using AddItem_t = uint8_t(__fastcall *)(uintptr_t, uintptr_t, void *);
        AddItem_t AddItem_original = nullptr;
        AddItem_t RemoveItem_original = nullptr; // RemoveItem(inventory, item, context) 0x140ACE640, same shape
        std::atomic_int gTraced {0};
        std::atomic_int gAdds {0}, gRemoves {0}, gUndescribed {0};

        struct Seen {
            char name[96];
            uint32_t kind, pouch, reason;
        };

        bool Describe(uintptr_t item, const void *ctx, Seen *out) {
            __try {
                const uintptr_t type = item ? *reinterpret_cast<const uintptr_t *>(item + 0x08) : 0;
                if (!type) {
                    return false;
                }
                const char *name = *reinterpret_cast<const uint8_t *>(type + 0xA7) ? *reinterpret_cast<const char *const *>(type + 0x98) : reinterpret_cast<const char *>(type + 0x98);
                size_t i         = 0;
                for (; name && i + 1 < sizeof(out->name) && name[i]; ++i) {
                    out->name[i] = name[i];
                }
                out->name[i] = 0;
                out->kind    = *reinterpret_cast<const uint32_t *>(type + 0x128);
                out->pouch   = *reinterpret_cast<const uint32_t *>(type + 0x12C);
                const uintptr_t c = reinterpret_cast<uintptr_t>(ctx);
                out->reason       = c > 0x10000 ? *reinterpret_cast<const uint32_t *>(c + 0x58) : static_cast<uint32_t>(c);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uint8_t __fastcall AddItemHook(uintptr_t inventory, uintptr_t item, void *ctx) {
            // Described first: an item added to a stack it joins is gone afterwards.
            Seen seen {};
            const bool described = Describe(item, ctx, &seen);
            const uint8_t result = AddItem_original(inventory, item, ctx);
            ++gAdds;
            if (!described) {
                ++gUndescribed;
            }
            else if (gTraced.fetch_add(1) < 3000) {
                Core::Trace("inventory add: %s (kind %u, pouch %u, reason 0x%X) to %p item %p -> %u", seen.name, seen.kind, seen.pouch, seen.reason, reinterpret_cast<void *>(inventory), reinterpret_cast<void *>(item), result);
            }
            return result;
        }

        uint8_t __fastcall RemoveItemHook(uintptr_t inventory, uintptr_t item, void *ctx) {
            Seen seen {};
            ++gRemoves;
            const bool known     = Describe(item, ctx, &seen) && gTraced.fetch_add(1) < 3000;
            const uint8_t result = RemoveItem_original(inventory, item, ctx);
            if (known) {
                Core::Trace("inventory remove: %s (kind %u, pouch %u, reason 0x%X) from %p item %p -> %u", seen.name, seen.kind, seen.pouch, seen.reason, reinterpret_cast<void *>(inventory), reinterpret_cast<void *>(item), result);
            }
            return result;
        }
    } // namespace

    std::string DescribeInventoryWatch() {
        char text[160];
        std::snprintf(text, sizeof(text), "%d adds, %d removes, %d not described, %d traced", gAdds.load(), gRemoves.load(), gUndescribed.load(), gTraced.load());
        return text;
    }

    bool InitInventoryWatch() {
        void *target = reinterpret_cast<void *>(FindPattern("48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B F1 49 8B F8 48 8B CA"));
        if (!target) {
            Core::Trace("inventory watch: AddItem not found");
            return false;
        }
        const MH_STATUS status = MH_CreateHook(target, reinterpret_cast<void *>(&AddItemHook), reinterpret_cast<void **>(&AddItem_original));
        Core::Trace("inventory watch: AddItem at %p, hook %s", target, status == MH_OK ? "made" : "FAILED");
        void *remove = reinterpret_cast<void *>(FindPattern("48 89 5C 24 08 48 89 74 24 18 57 48 83 EC 40 49 8B F0 48 8B DA 4C 8B C2 48 8B F9 48 8D 54 24 68 E8 ? ? ? ? 4C 8B 43 08 48 8D 54 24 58 45 33 C9 C6 44 24 20 00 48 8B"));
        const MH_STATUS removeStatus = remove ? MH_CreateHook(remove, reinterpret_cast<void *>(&RemoveItemHook), reinterpret_cast<void **>(&RemoveItem_original)) : MH_ERROR_NOT_EXECUTABLE;
        Core::Trace("inventory watch: RemoveItem at %p, hook %s", remove, removeStatus == MH_OK ? "made" : "FAILED");
        return status == MH_OK;
    }
} // namespace AvatarMP::Game
