#include <utils/safe_win32.h>

#include "inventory_watch.h"

#include "appearance.h"
#include "patterns.h"
#include "wallet.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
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

        // The server's sync writing to the game (game's server thread): its own adds and removes are not
        // the player's, and the wallet amounts it set are not reported back (until the time given).
        std::atomic_bool gApplying {false};
        struct Echo {
            int64_t amount;
            ULONGLONG until;
        };
        std::map<std::string, Echo> gEchoes; // under gEventsMutex

        void Record(uintptr_t inventory, const Seen &seen, int64_t delta) {
            if (!inventory || inventory != gLocalInventory.load() || gApplying.load()) {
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

    namespace {
        // --- The server's counts written into the game (InventoryCall "sync") ---
        constexpr int kReasonSync        = 0x17; // Script: replicated to our own client realm, so the menu shows it
        constexpr ULONGLONG kLoadedAfter = 12000; // a new agent's inventory and wallet are loaded by then
        constexpr int kMaxPerItem        = 64;    // non-wallet items added or removed per item and sync

        struct Target {
            std::map<std::string, int64_t> counts;
            std::vector<std::string> prefixes;
        };
        std::mutex gSyncMutex;
        Target gTarget;              // under gSyncMutex
        uint64_t gTargetVersion = 0; // under gSyncMutex
        std::string gSyncReport = "no sync yet"; // under gSyncMutex
        // Game's server thread only.
        std::atomic<uint64_t> gAppliedVersion {0}; // read by syncstate
        uintptr_t gSyncAgent     = 0;
        ULONGLONG gSyncAgentAt   = 0;
        ULONGLONG gSyncTriedAt   = 0;

        struct TypeInfo {
            uintptr_t type;
            uint32_t kind, pouch;
        };
        std::map<std::string, TypeInfo> gTypes; // game's server thread, built once
        bool gTypesBuilt = false;

        bool ReadDatabase(uintptr_t *array, uint32_t *count) {
            __try {
                const uintptr_t base  = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                const uintptr_t realm = *reinterpret_cast<const uintptr_t *>(base + 0x98ADBC0);
                const uintptr_t db    = realm ? *reinterpret_cast<const uintptr_t *>(realm + 0x218) : 0;
                if (!db) {
                    return false;
                }
                *array = *reinterpret_cast<const uintptr_t *>(db + 0x08);
                *count = *reinterpret_cast<const uint32_t *>(db + 0x10);
                return *array && *count && *count < 200000;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool ReadTypeAt(uintptr_t array, uint32_t i, uintptr_t *type, uint32_t *kind, uint32_t *pouch) {
            __try {
                *type = *reinterpret_cast<const uintptr_t *>(array + i * 8);
                if (!*type) {
                    return false;
                }
                *kind  = *reinterpret_cast<const uint32_t *>(*type + 0x128);
                *pouch = *reinterpret_cast<const uint32_t *>(*type + 0x12C);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        bool BuildTypes() {
            if (gTypesBuilt) {
                return true;
            }
            uintptr_t array = 0;
            uint32_t count  = 0;
            if (!ReadDatabase(&array, &count)) {
                return false;
            }
            char name[96];
            for (uint32_t i = 0; i < count; ++i) {
                uintptr_t type = 0;
                uint32_t kind = 0, pouch = 0;
                if (ReadTypeAt(array, i, &type, &kind, &pouch) && TypeName(type, name, sizeof(name))) {
                    gTypes.emplace(name, TypeInfo {type, kind, pouch});
                }
            }
            gTypesBuilt = !gTypes.empty();
            Core::Trace("inventory sync: %zu item types", gTypes.size());
            return gTypesBuilt;
        }

        // The kinds a sync may touch: stackable materials, stackables and food, in the material, food,
        // ammo-material, food and quick-consume pouches. Never quest (19, pouch 8), gear, tools, weapons.
        bool Touchable(const TypeInfo &t) {
            const bool kind  = t.kind == 0 || t.kind == 3 || t.kind == 17;
            const bool pouch = t.pouch <= 3 || t.pouch == 12;
            return kind && pouch;
        }

        void Apply(uintptr_t agent, const Target &target, std::string &report) {
            // What the game holds now: wallet amounts, and the pouch items (markers too) one by one.
            std::map<std::string, int64_t> wallet;
            for (const auto &w : ReadWallet(agent)) {
                wallet[w.item] = w.amount;
            }
            std::map<std::string, int64_t> pouched;
            uintptr_t inventory = 0;
            if (ReadInventory(agent, &inventory) && inventory) {
                static uintptr_t types[4096];
                char name[96];
                for (const uint32_t pouch : kCountedPouches) {
                    const uint32_t n = ReadPouchTypes(inventory, pouch, types, 4096);
                    for (uint32_t i = 0; i < n; ++i) {
                        if (TypeName(types[i], name, sizeof(name))) {
                            ++pouched[name];
                        }
                    }
                }
            }
            const auto covered = [&](const std::string &item) {
                for (const auto &p : target.prefixes) {
                    if (!p.empty() && item.compare(0, p.size(), p) == 0) {
                        return true;
                    }
                }
                return false;
            };
            std::set<std::string> names;
            for (const auto &[item, count] : target.counts) {
                names.insert(item);
            }
            for (const auto &[item, amount] : wallet) {
                if (covered(item)) {
                    names.insert(item);
                }
            }
            for (const auto &[item, count] : pouched) {
                if (covered(item)) {
                    names.insert(item);
                }
            }
            int changed = 0, same = 0, skipped = 0;
            const ULONGLONG now = GetTickCount64();
            char line[256];
            for (const auto &item : names) {
                const auto t      = target.counts.find(item);
                const int64_t want = t == target.counts.end() ? 0 : std::max<int64_t>(0, t->second);
                const auto info   = gTypes.find(item);
                if (info == gTypes.end() || !Touchable(info->second)) {
                    ++skipped;
                    if (info == gTypes.end()) {
                        Core::Trace("inventory sync: %s skipped (no such item type)", item.c_str());
                    }
                    else {
                        Core::Trace("inventory sync: %s skipped (kind %u, pouch %u)", item.c_str(), info->second.kind, info->second.pouch);
                    }
                    continue;
                }
                const uintptr_t type = info->second.type;
                if (IsWalletItem(item)) {
                    const auto w        = wallet.find(item);
                    const int64_t have  = w == wallet.end() ? 0 : w->second;
                    const bool marker   = pouched.count(item) != 0;
                    if (have == want && marker == (want > 0)) {
                        ++same;
                        continue;
                    }
                    int added = 0, removed = 0;
                    if (want > 0 && !marker) {
                        added = AddItemsOfType(agent, type, 1, kReasonSync); // the marker, and +1 in the wallet
                    }
                    int64_t after = SetWalletAmount(agent, item, want);
                    if (want == 0 && marker) {
                        removed = RemoveItemsOfType(agent, type, 1, kReasonSync);
                        after   = SetWalletAmount(agent, item, 0);
                    }
                    {
                        std::lock_guard lock(gEventsMutex);
                        gEchoes[item] = {want, now + 3000};
                    }
                    ++changed;
                    std::snprintf(line, sizeof(line), "inventory sync: %s wallet %lld -> %lld (now %lld, marker %s%s)", item.c_str(), static_cast<long long>(have), static_cast<long long>(want),
                        static_cast<long long>(after), marker ? "kept" : "none", added > 0 ? ", added" : removed > 0 ? ", removed" : "");
                    Core::Trace("%s", line);
                    continue;
                }
                const auto p       = pouched.find(item);
                const int64_t have = p == pouched.end() ? 0 : p->second;
                if (have == want) {
                    ++same;
                    continue;
                }
                const int n    = static_cast<int>(std::min<int64_t>(kMaxPerItem, have < want ? want - have : have - want));
                const int done = have < want ? AddItemsOfType(agent, type, n, kReasonSync) : RemoveItemsOfType(agent, type, n, kReasonSync);
                ++changed;
                Core::Trace("inventory sync: %s items %lld -> %lld (%s %d of %d)", item.c_str(), static_cast<long long>(have), static_cast<long long>(want), have < want ? "added" : "removed", done, n);
            }
            std::snprintf(line, sizeof(line), "%d changed, %d already right, %d skipped (of %zu items; server lists %zu)", changed, same, skipped, names.size(), target.counts.size());
            report = line;
            Core::Trace("inventory sync: %s", line);
        }

        void SyncServerTick(uintptr_t agent) {
            const ULONGLONG now = GetTickCount64();
            if (agent != gSyncAgent) {
                gSyncAgent      = agent;
                gSyncAgentAt    = now;
                gAppliedVersion = 0; // a new character: its inventory is the game's again
            }
            if (!agent || now - gSyncAgentAt < kLoadedAfter || now - gSyncTriedAt < 500) {
                return;
            }
            Target target;
            uint64_t version = 0;
            {
                std::lock_guard lock(gSyncMutex);
                version = gTargetVersion;
                if (!version || version == gAppliedVersion) {
                    return;
                }
                target = gTarget;
            }
            gSyncTriedAt = now;
            if (!BuildTypes() || ReadWallet(agent).empty()) {
                return; // not loaded yet: tried again
            }
            // The player's own changes so far are read first: they are reported, not overwritten.
            WalletReadNow(agent);
            std::string report;
            gApplying = true;
            Apply(agent, target, report);
            gApplying = false;
            WalletReadNow(agent); // our writes become the baseline
            gAppliedVersion = version;
            std::lock_guard lock(gSyncMutex);
            gSyncReport = report;
        }

        std::string SetTarget(const std::string &args) {
            const auto in = nlohmann::json::parse(args, nullptr, false);
            if (!in.is_object() || !in.contains("items") || !in.contains("prefixes") || !in["prefixes"].is_array()) {
                return "{\"error\":\"expected {items: {name: count}, prefixes: [...]}\"}";
            }
            Target target;
            const auto &items = in["items"];
            if (items.is_object()) {
                for (const auto &[name, count] : items.items()) {
                    if (count.is_number() && name.size() < 96) {
                        target.counts[name] = std::max<int64_t>(0, count.get<int64_t>());
                    }
                }
            }
            else if (items.is_array()) {
                for (const auto &e : items) {
                    if (e.is_object() && e.contains("item") && e["item"].is_string() && e.contains("count") && e["count"].is_number()) {
                        target.counts[e["item"].get<std::string>()] = std::max<int64_t>(0, e["count"].get<int64_t>());
                    }
                }
            }
            for (const auto &p : in["prefixes"]) {
                if (p.is_string() && p.get_ref<const std::string &>().size() >= 4) {
                    target.prefixes.push_back(p.get<std::string>());
                }
            }
            const bool resend = in.value("resend", false);
            std::lock_guard lock(gSyncMutex);
            const bool same = target.counts == gTarget.counts && target.prefixes == gTarget.prefixes;
            if (!(resend && same && gTargetVersion)) {
                gTarget = std::move(target);
                ++gTargetVersion;
            }
            char out[96];
            std::snprintf(out, sizeof(out), "{\"version\":%llu}", static_cast<unsigned long long>(gTargetVersion));
            return out;
        }
    } // namespace

    void InventoryWatchServerTick(uintptr_t localAgent) {
        uintptr_t inventory = 0;
        if (ReadInventory(localAgent, &inventory)) {
            gLocalInventory = inventory;
        }
        SyncServerTick(localAgent);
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
            {
                // The sync's own write (or the game finishing it later): not the player's.
                std::lock_guard lock(gEventsMutex);
                const auto echo = gEchoes.find(c.item);
                if (echo != gEchoes.end() && now < echo->second.until && c.amount == echo->second.amount) {
                    continue;
                }
            }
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

    std::string InventoryCall(const std::string &op, const std::string &args) {
        std::string out;
        if (op == "sync") {
            return SetTarget(args);
        }
        if (op == "syncstate") {
            std::lock_guard lock(gSyncMutex);
            std::string text;
            AppendEscaped(text, gSyncReport);
            char number[96];
            std::snprintf(number, sizeof(number), "{\"version\":%llu,\"applied\":%llu,\"report\":\"", static_cast<unsigned long long>(gTargetVersion), static_cast<unsigned long long>(gAppliedVersion.load()));
            return number + text + "\"}";
        }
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
