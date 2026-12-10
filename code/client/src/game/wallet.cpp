#include <utils/safe_win32.h>

#include "wallet.h"

#include "patterns.h"

#include "core/crash.h"
#include "core/trace.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <map>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        constexpr uintptr_t kServerRealmObject = 0x98ADBC0; // realm -> +0x218 item database
        constexpr uintptr_t kAgentWallet       = 0x738;
        constexpr uint32_t kMaxEntries         = 4096;

        using Key = std::array<uint8_t, 16>;

        struct RawEntry {
            uint8_t key[16];
            int64_t amount;
        };

        // The store's entries: *(store+0x18) -> +0x08 entry pointers, +0x10 count; entry +0x08 key, +0x18 amount.
        uint32_t ReadEntries(uintptr_t agent, RawEntry *out, uint32_t max) {
            uint32_t n = 0;
            __try {
                const uintptr_t store = agent ? *reinterpret_cast<const uintptr_t *>(agent + kAgentWallet) : 0;
                const uintptr_t table = store ? *reinterpret_cast<const uintptr_t *>(store + 0x18) : 0;
                if (!table) {
                    return 0;
                }
                const uintptr_t array = *reinterpret_cast<const uintptr_t *>(table + 0x08);
                const uint32_t count  = *reinterpret_cast<const uint32_t *>(table + 0x10);
                for (uint32_t i = 0; array && i < count && n < max; ++i) {
                    const uintptr_t entry = *reinterpret_cast<const uintptr_t *>(array + i * 8);
                    if (!entry) {
                        continue;
                    }
                    std::memcpy(out[n].key, reinterpret_cast<const void *>(entry + 0x08), 16);
                    out[n].amount = *reinterpret_cast<const int64_t *>(entry + 0x18);
                    ++n;
                }
            }
            __except (AVATARMP_EXCEPT) {
            }
            return n;
        }

        // One item type: its wallet key, when its kind has stackable data (material, stackable, food, tool).
        bool TypeKey(uintptr_t type, uint8_t *key, char *name, size_t size) {
            __try {
                const uint32_t kind = *reinterpret_cast<const uint32_t *>(type + 0x128);
                if (kind != 0 && kind != 2 && kind != 3 && kind != 17) {
                    return false;
                }
                const uintptr_t data = *reinterpret_cast<const uintptr_t *>(type + 0x1A8);
                if (!data) {
                    return false;
                }
                std::memcpy(key, reinterpret_cast<const void *>(data + 0x18), 16);
                const char *text = *reinterpret_cast<const uint8_t *>(type + 0xA7) ? *reinterpret_cast<const char *const *>(type + 0x98) : reinterpret_cast<const char *>(type + 0x98);
                size_t i         = 0;
                for (; text && i + 1 < size && text[i]; ++i) {
                    name[i] = text[i];
                }
                name[i] = 0;
                return i > 0;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        bool Database(uintptr_t *array, uint32_t *count) {
            __try {
                const uintptr_t base  = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
                const uintptr_t realm = *reinterpret_cast<const uintptr_t *>(base + kServerRealmObject);
                const uintptr_t db    = realm ? *reinterpret_cast<const uintptr_t *>(realm + 0x218) : 0;
                if (!db) {
                    return false;
                }
                *array = *reinterpret_cast<const uintptr_t *>(db + 0x08);
                *count = *reinterpret_cast<const uint32_t *>(db + 0x10);
                return *array && *count;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }

        uintptr_t TypeAt(uintptr_t array, uint32_t i) {
            __try {
                return *reinterpret_cast<const uintptr_t *>(array + i * 8);
            }
            __except (AVATARMP_EXCEPT) {
                return 0;
            }
        }

        std::mutex gNamesMutex; // gNames is built once, then only read
        std::map<Key, std::string> gNames;
        std::map<std::string, Key> gKeys;
        std::atomic_bool gNamesBuilt {false};

        void BuildNames() {
            if (gNamesBuilt) {
                return;
            }
            uintptr_t array = 0;
            uint32_t count  = 0;
            if (!Database(&array, &count)) {
                return;
            }
            std::lock_guard lock(gNamesMutex);
            for (uint32_t i = 0; i < count; ++i) {
                const uintptr_t type = TypeAt(array, i);
                Key key {};
                char name[96];
                if (type && TypeKey(type, key.data(), name, sizeof(name)) && key != Key {}) {
                    gNames.emplace(key, name);
                    gKeys.emplace(name, key);
                }
            }
            gNamesBuilt = true;
            Core::Trace("wallet: %zu item types with a wallet key", gNames.size());
        }

        std::string NameOf(const Key &key) {
            std::lock_guard lock(gNamesMutex);
            const auto it = gNames.find(key);
            if (it != gNames.end()) {
                return it->second;
            }
            char text[40] = "key:";
            for (int i = 0; i < 16; ++i) {
                std::snprintf(text + 4 + i * 2, 3, "%02x", key[i]);
            }
            return text;
        }

        // The tick's baseline (server thread) and the changes found (any thread, under the mutex).
        uintptr_t gAgent = 0;
        std::map<Key, int64_t> gLast;
        ULONGLONG gReadAt = 0;
        std::mutex gChangesMutex;
        std::vector<WalletChange> gChanges;
        std::vector<WalletAmount> gLastNamed; // under gChangesMutex

        std::map<Key, int64_t> Snapshot(uintptr_t agent) {
            static RawEntry entries[kMaxEntries];
            const uint32_t n = ReadEntries(agent, entries, kMaxEntries);
            std::map<Key, int64_t> out;
            for (uint32_t i = 0; i < n; ++i) {
                Key key;
                std::memcpy(key.data(), entries[i].key, 16);
                out[key] = entries[i].amount;
            }
            return out;
        }
    } // namespace

    std::vector<WalletAmount> ReadWallet(uintptr_t agent) {
        BuildNames();
        std::vector<WalletAmount> out;
        for (const auto &[key, amount] : Snapshot(agent)) {
            out.push_back({NameOf(key), amount});
        }
        return out;
    }

    void WalletServerTick(uintptr_t localAgent) {
        const ULONGLONG now = GetTickCount64();
        if (now - gReadAt < 250) {
            return;
        }
        gReadAt = now;
        BuildNames();
        auto current = Snapshot(localAgent);
        {
            std::vector<WalletAmount> named;
            for (const auto &[key, amount] : current) {
                named.push_back({NameOf(key), amount});
            }
            std::lock_guard lock(gChangesMutex);
            gLastNamed.swap(named);
        }
        // A new character: its first 10 s are its baseline (the game fills the wallet after the spawn).
        static ULONGLONG agentAt = 0;
        if (localAgent != gAgent || current.empty() || now - agentAt < 10000) {
            if (localAgent != gAgent) {
                agentAt = now;
            }
            gAgent = localAgent;
            gLast  = std::move(current);
            return;
        }
        std::vector<WalletChange> found;
        for (const auto &[key, amount] : current) {
            const auto it        = gLast.find(key);
            const int64_t before = it == gLast.end() ? 0 : it->second;
            if (amount != before) {
                found.push_back({NameOf(key), amount - before, amount});
            }
        }
        for (const auto &[key, amount] : gLast) {
            if (amount && !current.count(key)) {
                found.push_back({NameOf(key), -amount, 0});
            }
        }
        gLast = std::move(current);
        if (found.empty()) {
            return;
        }
        for (const auto &c : found) {
            Core::Trace("wallet: %s %+lld (now %lld)", c.item.c_str(), static_cast<long long>(c.delta), static_cast<long long>(c.amount));
        }
        std::lock_guard lock(gChangesMutex);
        for (auto &c : found) {
            if (gChanges.size() < 1024) {
                gChanges.push_back(std::move(c));
            }
        }
    }

    void WalletReadNow(uintptr_t localAgent) {
        gReadAt = 0;
        WalletServerTick(localAgent);
    }

    namespace {
        // The ammo component's reserve setter (appearance.cpp ResolveAmmo, docs/re/ammo.md): it writes
        // the wallet amount of a key; tried on every wallet key.
        using GetWallet_t  = int(__fastcall *)(uintptr_t, uintptr_t);
        using SetReserve_t = void(__fastcall *)(uintptr_t, int, uintptr_t);
        GetWallet_t gGetWallet   = nullptr;
        SetReserve_t gSetReserve = nullptr;

        void ResolveSetter() {
            static bool resolved = false;
            if (resolved) {
                return;
            }
            resolved             = true;
            const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            const auto site      = FindPattern("48 8B 9B 48 02 00 00 48 8B D6 48 8B CB E8 ? ? ? ? 4C 8B C6 48 8B CB 8D 14 28 E8");
            if (site == base + 0xAE9AF7) {
                gGetWallet  = reinterpret_cast<GetWallet_t>(site + 0x12 + *reinterpret_cast<const int32_t *>(site + 0x0E));
                gSetReserve = reinterpret_cast<SetReserve_t>(site + 0x20 + *reinterpret_cast<const int32_t *>(site + 0x1C));
            }
            Core::Trace("wallet: setter %p, getter %p", reinterpret_cast<void *>(gSetReserve), reinterpret_cast<void *>(gGetWallet));
        }

        bool CallSet(uintptr_t agent, const uint8_t *key, int amount) {
            __try {
                const uintptr_t ammo  = *reinterpret_cast<const uintptr_t *>(agent + 0x248);
                const uintptr_t store = *reinterpret_cast<const uintptr_t *>(agent + kAgentWallet);
                if (!ammo || !store) {
                    return false;
                }
                const uint8_t quiet                        = *reinterpret_cast<const uint8_t *>(store + 0x20);
                *reinterpret_cast<uint8_t *>(store + 0x20) = 1; // no save write
                gSetReserve(ammo, amount, reinterpret_cast<uintptr_t>(key));
                *reinterpret_cast<uint8_t *>(store + 0x20) = quiet;
                return true;
            }
            __except (AVATARMP_EXCEPT) {
                return false;
            }
        }
    } // namespace

    int64_t SetWalletAmount(uintptr_t agent, const std::string &item, int64_t amount) {
        BuildNames();
        ResolveSetter();
        Key key {};
        {
            std::lock_guard lock(gNamesMutex);
            const auto it = gKeys.find(item);
            if (it == gKeys.end()) {
                return -1;
            }
            key = it->second;
        }
        if (!gSetReserve || amount < 0 || amount > 0x7FFFFFFF || !CallSet(agent, key.data(), static_cast<int>(amount))) {
            return -1;
        }
        for (const auto &[k, now] : Snapshot(agent)) {
            if (k == key) {
                // Our own write: the baseline follows, it is not a change of the player's.
                if (agent == gAgent) {
                    gLast[k] = now;
                }
                return now;
            }
        }
        return 0;
    }

    std::vector<WalletAmount> LastWallet() {
        std::lock_guard lock(gChangesMutex);
        return gLastNamed;
    }

    bool IsWalletItem(const std::string &item) {
        std::lock_guard lock(gNamesMutex);
        return gKeys.count(item) != 0;
    }

    std::vector<WalletChange> TakeWalletChanges() {
        std::lock_guard lock(gChangesMutex);
        std::vector<WalletChange> out;
        out.swap(gChanges);
        return out;
    }
} // namespace AvatarMP::Game
