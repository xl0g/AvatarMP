#include <utils/safe_win32.h>

#include "inventory_watch.h"

#include "patterns.h"
#include "wallet.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    namespace {
        // AddItem(inventory, item, context) 0x140A8A810; context +0x58 = reason (item_catalog.md 2.3).
        using AddItem_t = uint8_t(__fastcall *)(uintptr_t, uintptr_t, void *);
        AddItem_t AddItem_original = nullptr;
        AddItem_t RemoveItem_original = nullptr; // RemoveItem(inventory, item, context) 0x140ACE660, same shape
        std::atomic_int gTraced {0};
        std::atomic_int gAdds {0}, gRemoves {0}, gUndescribed {0};

        // Harvest reports (SetHarvestCapture): what harvesting gives, handed to the scripts too.
        constexpr uint32_t kReasonHarvest = 0x18;
        std::atomic_int gHarvestMode {0};
        std::mutex gHarvestMutex;
        std::vector<HarvestedItem> gHarvests;

        struct Seen {
            char name[96];
            uint32_t kind, pouch, reason;
            uint32_t raw[24]; // the item's first 0x60 bytes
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
                std::memcpy(out->raw, reinterpret_cast<const void *>(item), sizeof(out->raw));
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

        // TODO: the stack count's place in the item, once measured (the trace's item bytes).
        uint32_t ItemCount(const Seen &) {
            return 1;
        }

        // Our character's inventory (InventoryWatchServerTick): only its changes are events.
        std::atomic<uintptr_t> gLocalInventory {0};
        std::mutex gEventsMutex;
        std::vector<InventoryEvent> gEvents;

        // An item of ours added or taken: an event, unless its count lives in the wallet (the wallet's
        // own changes are the events then: game/wallet.h).
        // The last add of each wallet item by reason (its marker item): the wallet change that follows is
        // given that reason (a harvest of a wallet item shows as a wallet change only).
        struct LastAdd {
            uint32_t reason;
            ULONGLONG at;
        };
        std::map<std::string, LastAdd> gLastAdds; // under gEventsMutex

        void Record(uintptr_t inventory, const Seen &seen, int64_t delta) {
            if (!inventory || inventory != gLocalInventory.load()) {
                return;
            }
            std::lock_guard lock(gEventsMutex);
            if (IsWalletItem(seen.name)) {
                if (delta > 0) {
                    gLastAdds[seen.name] = {seen.reason, GetTickCount64()};
                }
                return;
            }
            if (gEvents.size() < 1024) {
                gEvents.push_back({seen.name, delta, -1, seen.reason, false});
            }
        }

        AddItem_t RemoveOne_original = nullptr; // RemoveOne(inventory, item, context) 0x140AAB860: eating a non-stackable

        uint8_t __fastcall AddItemHook(uintptr_t inventory, uintptr_t item, void *ctx) {
            // Described first: an item added to a stack it joins is gone afterwards.
            Seen seen {};
            const bool described = Describe(item, ctx, &seen);
            // Harvest reported to the scripts (mode 1: the game keeps it as well; mode 2: the game's add skipped).
            const int mode = described && seen.reason == kReasonHarvest ? gHarvestMode.load() : 0;
            if (mode != 0) {
                std::lock_guard lock(gHarvestMutex);
                if (gHarvests.size() < 256) {
                    gHarvests.push_back({seen.name, ItemCount(seen)});
                }
            }
            if (mode == 2) {
                Core::Trace("inventory add: %s harvested, kept for the script only (game add skipped)", seen.name);
                return 1;
            }
            const uint8_t result = AddItem_original(inventory, item, ctx);
            ++gAdds;
            if (!described) {
                ++gUndescribed;
                return result;
            }
            if (result) {
                Record(inventory, seen, static_cast<int64_t>(ItemCount(seen)));
            }
            if (gTraced.fetch_add(1) < 3000) {
                Core::Trace("inventory add: %s (kind %u, pouch %u, reason 0x%X) to %p item %p -> %u", seen.name, seen.kind, seen.pouch, seen.reason, reinterpret_cast<void *>(inventory), reinterpret_cast<void *>(item), result);
            }
            return result;
        }

        uint8_t __fastcall RemoveItemHook(uintptr_t inventory, uintptr_t item, void *ctx) {
            Seen seen {};
            ++gRemoves;
            const bool described = Describe(item, ctx, &seen);
            const uint8_t result = RemoveItem_original(inventory, item, ctx);
            if (described && result) {
                Record(inventory, seen, -static_cast<int64_t>(ItemCount(seen)));
            }
            if (described && gTraced.fetch_add(1) < 3000) {
                Core::Trace("inventory remove: %s (kind %u, pouch %u, reason 0x%X) from %p item %p -> %u", seen.name, seen.kind, seen.pouch, seen.reason, reinterpret_cast<void *>(inventory), reinterpret_cast<void *>(item), result);
            }
            return result;
        }

        uint8_t __fastcall RemoveOneHook(uintptr_t inventory, uintptr_t item, void *ctx) {
            Seen seen {};
            const bool described = Describe(item, ctx, &seen);
            const uint8_t result = RemoveOne_original(inventory, item, ctx);
            if (described && result) {
                Record(inventory, seen, -1);
            }
            if (described && gTraced.fetch_add(1) < 3000) {
                Core::Trace("inventory remove one: %s (kind %u, pouch %u, reason 0x%X) from %p -> %u", seen.name, seen.kind, seen.pouch, seen.reason, reinterpret_cast<void *>(inventory), result);
            }
            return result;
        }

        bool ReadInventory(uintptr_t agent, uintptr_t *inventory) {
            __try {
                *inventory = agent ? *reinterpret_cast<const uintptr_t *>(agent + 0x210) : 0;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        void AppendEscaped(std::string &out, const std::string &text) {
            for (const char c : text) {
                if (c == '"' || c == '\\') {
                    out += '\\';
                }
                if (static_cast<unsigned char>(c) >= 0x20) {
                    out += c;
                }
            }
        }
    } // namespace

    namespace {
        // The pouches' items: pouch object *(inventory+0x28+pouch*8), +0x08 handle array, +0x10 count;
        // handle +0x28 item, item +0x08 type (measured 2026-12-08).
        constexpr uint32_t kCountedPouches[] = {0, 1, 2, 3, 12}; // materials, food materials, ammo materials, food, quick consume
        std::mutex gPouchMutex;
        std::map<std::string, int64_t> gPouchItems; // as last read (under gPouchMutex)

        uint32_t ReadPouchTypes(uintptr_t inventory, uint32_t pouch, uintptr_t *types, uint32_t max) {
            uint32_t n = 0;
            __try {
                const uintptr_t object = *reinterpret_cast<const uintptr_t *>(inventory + 0x28 + pouch * 8);
                if (!object) {
                    return 0;
                }
                const uintptr_t array = *reinterpret_cast<const uintptr_t *>(object + 0x08);
                const uint32_t count  = *reinterpret_cast<const uint32_t *>(object + 0x10);
                for (uint32_t i = 0; array && i < count && i < 4096 && n < max; ++i) {
                    const uintptr_t handle = *reinterpret_cast<const uintptr_t *>(array + i * 8);
                    const uintptr_t item   = handle ? *reinterpret_cast<const uintptr_t *>(handle + 0x28) : 0;
                    const uintptr_t type   = item ? *reinterpret_cast<const uintptr_t *>(item + 0x08) : 0;
                    if (type) {
                        types[n++] = type;
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            return n;
        }

        bool TypeName(uintptr_t type, char *out, size_t size) {
            __try {
                const char *name = *reinterpret_cast<const uint8_t *>(type + 0xA7) ? *reinterpret_cast<const char *const *>(type + 0x98) : reinterpret_cast<const char *>(type + 0x98);
                size_t i         = 0;
                for (; name && i + 1 < size && name[i]; ++i) {
                    out[i] = name[i];
                }
                out[i] = 0;
                return i > 0;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    void InventoryWatchServerTick(uintptr_t localAgent) {
        uintptr_t inventory = 0;
        if (ReadInventory(localAgent, &inventory)) {
            gLocalInventory = inventory;
        }
        static ULONGLONG readAt = 0;
        const ULONGLONG now     = GetTickCount64();
        if (!inventory || now - readAt < 1000) {
            return;
        }
        readAt = now;
        std::map<std::string, int64_t> found;
        static uintptr_t types[4096];
        char name[96];
        for (const uint32_t pouch : kCountedPouches) {
            const uint32_t n = ReadPouchTypes(inventory, pouch, types, 4096);
            for (uint32_t i = 0; i < n; ++i) {
                if (TypeName(types[i], name, sizeof(name)) && !IsWalletItem(name)) {
                    ++found[name];
                }
            }
        }
        std::lock_guard lock(gPouchMutex);
        gPouchItems.swap(found);
    }

    std::vector<InventoryEvent> TakeInventoryEvents() {
        std::vector<InventoryEvent> out;
        {
            std::lock_guard lock(gEventsMutex);
            out.swap(gEvents);
        }
        const ULONGLONG now = GetTickCount64();
        for (auto &c : TakeWalletChanges()) {
            uint32_t reason = 0xFFFFFFFF;
            if (c.delta > 0) {
                std::lock_guard lock(gEventsMutex);
                const auto it = gLastAdds.find(c.item);
                if (it != gLastAdds.end() && now - it->second.at < 2000) {
                    reason = it->second.reason;
                    gLastAdds.erase(it);
                }
            }
            out.push_back({std::move(c.item), c.delta, c.amount, reason, true});
        }
        return out;
    }

    std::string InventoryCall(const std::string &op, const std::string &) {
        std::string out;
        char number[64];
        if (op == "events") {
            out = "[";
            bool first = true;
            for (const auto &e : TakeInventoryEvents()) {
                out += first ? "{\"item\":\"" : ",{\"item\":\"";
                first = false;
                AppendEscaped(out, e.item);
                std::snprintf(number, sizeof(number), "\",\"delta\":%lld,\"amount\":%lld,\"reason\":%d,\"wallet\":%s}", static_cast<long long>(e.delta), static_cast<long long>(e.amount),
                    e.reason == 0xFFFFFFFF ? -1 : static_cast<int>(e.reason), e.wallet ? "true" : "false");
                out += number;
            }
            return out + "]";
        }
        if (op == "wallet" || op == "stock") {
            // wallet: the wallet's counts; stock: those and the pouches' items (one each), what we own
            std::map<std::string, int64_t> all;
            for (const auto &w : LastWallet()) {
                all[w.item] += w.amount;
            }
            if (op == "stock") {
                std::lock_guard lock(gPouchMutex);
                for (const auto &[item, count] : gPouchItems) {
                    all[item] += count;
                }
            }
            out = "{";
            bool first = true;
            for (const auto &[item, amount] : all) {
                const WalletAmount w {item, amount};
                out += first ? "\"" : ",\"";
                first = false;
                AppendEscaped(out, w.item);
                std::snprintf(number, sizeof(number), "\":%lld", static_cast<long long>(w.amount));
                out += number;
            }
            return out + "}";
        }
        return "null";
    }

    void SetHarvestCapture(int mode) {
        gHarvestMode = mode;
        Core::Trace("inventory watch: harvest capture %d", mode);
    }

    int HarvestCapture() {
        return gHarvestMode.load();
    }

    std::vector<HarvestedItem> TakeHarvests() {
        std::lock_guard lock(gHarvestMutex);
        std::vector<HarvestedItem> out;
        out.swap(gHarvests);
        return out;
    }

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
        void *one = reinterpret_cast<void *>(FindPattern("48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 49 8B F0 48 8B FA 4C"));
        const uintptr_t expected = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + 0xAAB860;
        const MH_STATUS oneStatus = one && reinterpret_cast<uintptr_t>(one) == expected ? MH_CreateHook(one, reinterpret_cast<void *>(&RemoveOneHook), reinterpret_cast<void **>(&RemoveOne_original)) : MH_ERROR_NOT_EXECUTABLE;
        Core::Trace("inventory watch: RemoveOne at %p (expected %p), hook %s", one, reinterpret_cast<void *>(expected), oneStatus == MH_OK ? "made" : "FAILED");
        return status == MH_OK;
    }
} // namespace AvatarMP::Game
