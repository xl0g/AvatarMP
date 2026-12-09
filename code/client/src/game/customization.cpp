#include <utils/safe_win32.h>

#include "customization.h"

#include "appearance.h"
#include "keep_store.h"
#include "local_player.h"
#include "pvp.h"

#include "core/crash.h"
#include "core/trace.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <vector>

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

        constexpr uintptr_t kTypeSlot          = 0x130; // equipment slot (u32)

        // What characters draw with: each wearer has a copy of its colour features' colours, taken when it
        // puts them on, in small reflected arrays {vtable, entries*, u32 count, u32 capacity} of entries
        // {u32 slot, 4 x RGB} (0x34 bytes). Not reachable from the character by a pointer we know: found by
        // their vtable, scanning memory a few milliseconds per frame, and patched where slot and colours
        // match an item we changed (its colours before, as the game had them or as we last wrote them).
        constexpr uintptr_t kSlotColorArrayVtableRva = 0x8E220A0;
        constexpr uint32_t kEntrySize                = 0x34;

        using Colors12 = std::array<float, 12>;
        struct Wanted {
            uint32_t slot = 0;
            std::vector<Colors12> from; // colours a wearer may still hold
            Colors12 to {};
        };
        std::map<uintptr_t, Wanted> gWanted; // item type -> what its wearers should show (under gMutex)
        std::vector<uintptr_t> gRecords;     // arrays found by the last full scan (under gMutex)

        // The scan, a slice per frame (main thread only).
        std::atomic_bool gScanWanted {false};
        bool gScanning         = false;
        uintptr_t gScanAt      = 0;
        std::vector<uintptr_t> gScanFound;
        ULONGLONG gScannedAt   = 0;
        ULONGLONG gScanStart   = 0;

        struct Original {
            float color[4][3];
            float roughness[4];
            uintptr_t colors      = 0;
            uintptr_t roughnessAt = 0;
        };
        std::mutex gMutex;
        std::map<uintptr_t, Original> gOriginals; // item type -> its colours as the game had them

        // gOriginals kept on the process heap as well: a reloaded module still knows the game's colours of
        // the item types the previous one changed (Keep::Slot::ColorOriginals).
        struct KeptOriginals {
            uint32_t count;
            struct {
                uintptr_t type;
                Original original;
            } entries[256];
        };
        KeptOriginals *Kept() {
            auto *kept = reinterpret_cast<KeptOriginals *>(Keep::Get(Keep::Slot::ColorOriginals));
            if (!kept) {
                kept = static_cast<KeptOriginals *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(KeptOriginals)));
                Keep::Set(Keep::Slot::ColorOriginals, reinterpret_cast<uint64_t>(kept));
            }
            return kept;
        }
        // Under gMutex.
        void LoadKept() {
            static bool loaded = false;
            if (loaded) {
                return;
            }
            loaded = true;
            if (KeptOriginals *kept = Kept()) {
                for (uint32_t i = 0; i < kept->count && i < std::size(kept->entries); ++i) {
                    if (kept->entries[i].type) {
                        gOriginals[kept->entries[i].type] = kept->entries[i].original;
                    }
                }
            }
        }
        void SaveKept() {
            KeptOriginals *kept = Kept();
            if (!kept) {
                return;
            }
            uint32_t n = 0;
            for (const auto &[type, original] : gOriginals) {
                if (n == std::size(kept->entries)) {
                    break;
                }
                kept->entries[n].type     = type;
                kept->entries[n].original = original;
                ++n;
            }
            kept->count = n;
        }

        struct Located {
            uintptr_t type      = 0;
            uintptr_t colors    = 0;
            uintptr_t roughness = 0;
            uint32_t slot       = 0;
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
                out->slot      = *reinterpret_cast<const uint32_t *>(type + kTypeSlot);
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

        // One region's arrays (vtable match, sane count): up to max addresses in out. False if it faulted.
        size_t FindArrays(const uint8_t *base, size_t size, uint64_t vtable, uintptr_t *out, size_t max) {
            size_t found = 0;
            __try {
                const uint64_t *q = reinterpret_cast<const uint64_t *>(base);
                const size_t n    = size / 8;
                for (size_t i = 0; i + 3 <= n && found < max; ++i) {
                    if (q[i] != vtable) {
                        continue;
                    }
                    const uint32_t count = static_cast<uint32_t>(q[i + 2]), capacity = static_cast<uint32_t>(q[i + 2] >> 32);
                    if (q[i + 1] && count <= capacity && capacity <= 64) {
                        out[found++] = reinterpret_cast<uintptr_t>(&q[i]);
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            return found;
        }

        // Every array's entries of that slot holding one of `from` set to `to`. Returns how many.
        int PatchArray(uintptr_t array, uint64_t vtable, uint32_t slot, const std::vector<Colors12> &from, const Colors12 &to) {
            int patched = 0;
            __try {
                if (*reinterpret_cast<const uint64_t *>(array) != vtable) {
                    return 0;
                }
                const uintptr_t entries = *reinterpret_cast<const uintptr_t *>(array + 8);
                const uint32_t count    = *reinterpret_cast<const uint32_t *>(array + 0x10);
                for (uint32_t e = 0; entries && e < count && e < 64; ++e) {
                    const uintptr_t entry = entries + e * kEntrySize;
                    if (*reinterpret_cast<const uint32_t *>(entry) != slot) {
                        continue;
                    }
                    float *colors = reinterpret_cast<float *>(entry + 4);
                    bool same = true;
                    for (int k = 0; k < 12 && same; ++k) {
                        same = std::fabs(colors[k] - to[k]) < 1e-6f;
                    }
                    if (same) {
                        continue;
                    }
                    for (const auto &candidate : from) {
                        bool match = true;
                        for (int k = 0; k < 12 && match; ++k) {
                            match = std::fabs(colors[k] - candidate[k]) < 2e-4f;
                        }
                        if (match) {
                            std::memcpy(colors, to.data(), sizeof(float) * 12);
                            ++patched;
                            break;
                        }
                    }
                }
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            return patched;
        }

        struct ArrayDump {
            uint32_t count = 0;
            uint32_t slot[16] {};
            float first[16][3] {};
        };
        bool DumpArray(uintptr_t array, uint64_t vtable, ArrayDump *out) {
            __try {
                if (*reinterpret_cast<const uint64_t *>(array) != vtable) {
                    return false;
                }
                const uintptr_t entries = *reinterpret_cast<const uintptr_t *>(array + 8);
                out->count              = *reinterpret_cast<const uint32_t *>(array + 0x10);
                for (uint32_t e = 0; entries && e < out->count && e < 16; ++e) {
                    const uintptr_t entry = entries + e * kEntrySize;
                    out->slot[e]          = *reinterpret_cast<const uint32_t *>(entry);
                    std::memcpy(out->first[e], reinterpret_cast<const void *>(entry + 4), sizeof(float) * 3);
                }
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        uint64_t ArrayVtable() {
            return reinterpret_cast<uint64_t>(GetModuleHandleW(nullptr)) + kSlotColorArrayVtableRva;
        }

        // The wanted colours on every array found. Returns how many entries changed.
        int PatchAll() {
            std::vector<uintptr_t> records;
            std::vector<Wanted> wanted;
            {
                std::lock_guard lock(gMutex);
                records = gRecords;
                for (const auto &[type, w] : gWanted) {
                    wanted.push_back(w);
                }
            }
            const uint64_t vtable = ArrayVtable();
            int patched = 0;
            for (const uintptr_t array : records) {
                for (const auto &w : wanted) {
                    patched += PatchArray(array, vtable, w.slot, w.from, w.to);
                }
            }
            return patched;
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
            LoadKept();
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
                SaveKept();
            }
            Colors12 before {};
            if (!Copy(before.data(), reinterpret_cast<const void *>(at.colors), sizeof(float) * 12)) {
                return false;
            }
            bool ok = Copy(reinterpret_cast<void *>(at.colors), in.color, sizeof(in.color));
            if (ok && in.hasRoughness && at.roughness) {
                ok = Copy(reinterpret_cast<void *>(at.roughness), in.roughness, sizeof(in.roughness));
            }
            if (ok) {
                Wanted &w = gWanted[at.type];
                w.slot    = at.slot;
                Colors12 original {};
                std::memcpy(original.data(), gOriginals[at.type].color, sizeof(float) * 12);
                for (const Colors12 &c : {original, before}) {
                    if (std::find(w.from.begin(), w.from.end(), c) == w.from.end()) {
                        w.from.push_back(c);
                    }
                }
                if (w.from.size() > 256) {
                    w.from.erase(w.from.begin() + 1, w.from.begin() + 129); // the game's kept first
                }
                std::memcpy(w.to.data(), in.color, sizeof(float) * 12);
            }
            return ok;
        }

        void Restore(uintptr_t type) {
            std::lock_guard lock(gMutex);
            LoadKept();
            const auto it = gOriginals.find(type);
            if (it == gOriginals.end()) {
                return;
            }
            Colors12 now {};
            Copy(now.data(), reinterpret_cast<const void *>(it->second.colors), sizeof(float) * 12);
            Copy(reinterpret_cast<void *>(it->second.colors), it->second.color, sizeof(it->second.color));
            if (it->second.roughnessAt) {
                Copy(reinterpret_cast<void *>(it->second.roughnessAt), it->second.roughness, sizeof(it->second.roughness));
            }
            const auto w = gWanted.find(type);
            if (w != gWanted.end()) {
                if (std::find(w->second.from.begin(), w->second.from.end(), now) == w->second.from.end()) {
                    w->second.from.push_back(now);
                }
                std::memcpy(w->second.to.data(), it->second.color, sizeof(float) * 12);
            }
            gOriginals.erase(it);
            SaveKept();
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
        if (!LocateSlot(slot, &at) || !Write(at, in)) {
            return false;
        }
        RefreshWorn();
        return true;
    }

    bool ReadItemColors(const uint8_t *guid, SlotColors &out, bool original) {
        Located at;
        if (!LocateType(FindClientItemType(guid), &at)) {
            return false;
        }
        if (original) {
            std::lock_guard lock(gMutex);
            LoadKept();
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
        }
        else if (!Write(at, *in)) {
            return false;
        }
        RefreshWorn();
        return true;
    }

    int RefreshWorn() {
        const int patched = PatchAll();
        // Nothing patched (a new wearer, arrays moved) or an old scan: a new one, its result patched too.
        if (!patched || GetTickCount64() - gScannedAt > 5000) {
            gScanWanted = true;
        }
        return patched;
    }

    void CustomizationFrame() {
        if (!gScanning) {
            // Characters made again (death, respawn, streaming) copy colours anew: while colours are changed
            // here, a new local character or a few seconds gone ask for a scan.
            static ULONGLONG checkedAt = 0;
            static uintptr_t lastLocal = 0;
            const ULONGLONG tick       = GetTickCount64();
            if (tick - checkedAt > 500) {
                checkedAt = tick;
                bool changed;
                {
                    std::lock_guard lock(gMutex);
                    changed = !gWanted.empty();
                }
                if (changed) {
                    // The game writes a wearer's colours again at times (a respawn): patched again.
                    if (const int again = PatchAll()) {
                        Core::Trace("customization: %d entries set back by the game, patched again", again);
                    }
                    LocalPlayerState local;
                    const uintptr_t entity = ReadLocalPlayer(local) ? local.entity : 0;
                    // A new local character at once; otherwise once a minute (each scan is ~3 ms a frame for
                    // seconds: every 10 s made it a near constant cost, perf audit 2026-12-09).
                    if (entity != lastLocal || tick - gScannedAt > 60000) {
                        lastLocal   = entity;
                        gScanWanted = true;
                    }
                }
            }
            if (!gScanWanted.exchange(false)) {
                return;
            }
            gScanning   = true;
            gScanAt     = 0x10000;
            gScanStart  = GetTickCount64();
            gScanFound.clear();
        }
        LARGE_INTEGER frequency, start, now;
        QueryPerformanceFrequency(&frequency);
        QueryPerformanceCounter(&start);
        const LONGLONG budget = frequency.QuadPart * 3 / 1000; // 3 ms a frame
        const uint64_t vtable = ArrayVtable();
        constexpr size_t kChunk = 4 << 20;
        MEMORY_BASIC_INFORMATION mbi {};
        uintptr_t found[256];
        for (;;) {
            QueryPerformanceCounter(&now);
            if (now.QuadPart - start.QuadPart > budget) {
                return;
            }
            if (VirtualQuery(reinterpret_cast<void *>(gScanAt), &mbi, sizeof(mbi)) != sizeof(mbi)) {
                break; // the end of the address space: done
            }
            const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
            const bool readable = mbi.State == MEM_COMMIT && mbi.Type == MEM_PRIVATE && !(mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) && (mbi.Protect & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE));
            if (!readable) {
                gScanAt = regionEnd;
                continue;
            }
            const size_t size = std::min<size_t>(kChunk, regionEnd - gScanAt);
            const size_t n    = FindArrays(reinterpret_cast<const uint8_t *>(gScanAt), size, vtable, found, std::size(found));
            gScanFound.insert(gScanFound.end(), found, found + n);
            gScanAt += size;
        }
        gScanning  = false;
        gScannedAt = GetTickCount64();
        {
            std::lock_guard lock(gMutex);
            gRecords = gScanFound;
        }
        const int patched = PatchAll();
        static size_t lastFound = 0;
        if (patched || gScanFound.size() != lastFound) {
            Core::Trace("customization: %zu colour arrays found, %d entries patched (scan %llu ms)", gScanFound.size(), patched, gScannedAt - gScanStart);
        }
        lastFound = gScanFound.size();
    }

    std::string DescribeColorArrays() {
        std::vector<uintptr_t> records;
        std::string text;
        char line[200];
        {
            std::lock_guard lock(gMutex);
            records = gRecords;
            for (const auto &[type, w] : gWanted) {
                std::snprintf(line, sizeof(line), "wanted %016llX slot %u to %.3f %.3f %.3f, from %zu:", static_cast<unsigned long long>(type), w.slot, w.to[0], w.to[1], w.to[2], w.from.size());
                text += line;
                for (size_t i = 0; i < w.from.size() && i < 6; ++i) {
                    std::snprintf(line, sizeof(line), " [%.3f %.3f %.3f | %.3f]", w.from[i][0], w.from[i][1], w.from[i][2], w.from[i][3]);
                    text += line;
                }
                text += "\n";
            }
        }
        const uint64_t vtable = ArrayVtable();
        for (const uintptr_t array : records) {
            ArrayDump dump;
            if (!DumpArray(array, vtable, &dump)) {
                std::snprintf(line, sizeof(line), "%016llX gone\n", static_cast<unsigned long long>(array));
                text += line;
                continue;
            }
            std::snprintf(line, sizeof(line), "%016llX %u entries:", static_cast<unsigned long long>(array), dump.count);
            text += line;
            for (uint32_t e = 0; e < dump.count && e < 16; ++e) {
                std::snprintf(line, sizeof(line), " [%u %.3f %.3f %.3f]", dump.slot[e], dump.first[e][0], dump.first[e][1], dump.first[e][2]);
                text += line;
            }
            text += "\n";
        }
        return text;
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

    void CustomizationServerTick(uintptr_t localAgent) {
        // A respawn colours our character from the game's own profile (its skin and eyes, not the items we
        // wear), and keeps doing so for a while: the colour features we changed worn again a few times after
        // it lives again, so its copies are the worn items' (docs/re/customization_colors.md).
        static uintptr_t lastAgent = 0;
        static bool wasDead        = false;
        static ULONGLONG aliveAt   = 0;
        static int step            = 0;
        constexpr ULONGLONG kSteps[] = {1000, 4000, 10000, 20000};
        const bool dead            = localAgent && IsDeadAgent(localAgent);
        const ULONGLONG tick       = GetTickCount64();
        if (localAgent != lastAgent || (wasDead && !dead)) {
            if (lastAgent || wasDead) {
                aliveAt = tick;
                step    = 0;
            }
            lastAgent = localAgent;
        }
        wasDead = dead;
        if (!aliveAt || dead || !localAgent) {
            return;
        }
        if (step >= static_cast<int>(std::size(kSteps))) {
            aliveAt = 0;
            return;
        }
        if (tick - aliveAt < kSteps[step]) {
            return;
        }
        ++step;
        std::vector<uint32_t> slots;
        {
            std::lock_guard lock(gMutex);
            for (const auto &[type, w] : gWanted) {
                if (std::find(slots.begin(), slots.end(), w.slot) == slots.end()) {
                    slots.push_back(w.slot);
                }
            }
        }
        int done = 0;
        for (const uint32_t slot : slots) {
            done += ReequipSlot(localAgent, slot) ? 1 : 0;
        }
        if (!slots.empty()) {
            Core::Trace("customization: our character lives again, %d colour features worn again (step %d)", done, step);
            gScanWanted = true;
        }
    }

    void RestoreSlotColors() {
        std::vector<uintptr_t> types;
        {
            std::lock_guard lock(gMutex);
            LoadKept();
            for (const auto &[type, original] : gOriginals) {
                types.push_back(type);
            }
        }
        for (const uintptr_t type : types) {
            Restore(type);
        }
        RefreshWorn();
    }
} // namespace AvatarMP::Game
