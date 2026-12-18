#include <utils/safe_win32.h>

#include "human_look.h"
#include "clothes_catalog.h"
#include "forms.h"
#include "keep_store.h"
#include "local_player.h"
#include "server_world.h"

#include "core/crash.h"
#include "core/live_console.h"
#include "core/trace.h"
#include "sdk/agent.h"
#include "sdk/call.h"
#include "sdk/patterns.h"

#include <MinHook.h>

#include <algorithm>
#include <cctype>
#include <set>
#include <cstring>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        std::vector<std::string> gLastBuilt;  // the last look that built (main thread)
        std::vector<std::string> gTrying;     // the look played last, its attach pending or done
        std::set<std::string> gUnbuildable;   // parts that never built on our human, left out of the lists
    } // namespace

    namespace {
        // docs/re/human_looks.md
        constexpr size_t kEngineString       = 0x10;      // char* (heap, flag byte +0xF set) or inline chars


        struct Look {
            EntityGuid guid;
            std::vector<std::string> parts;
            uintptr_t builtAgent = 0;
        };
        std::mutex gLooksMutex;
        std::vector<Look> gLooks;

        using BuildVisual_t                = uint64_t(__fastcall *)(uintptr_t);
        BuildVisual_t BuildVisual_original = nullptr;
        using StringAssign_t               = void(__fastcall *)(void *, const char *);
        using StringFree_t                 = void(__fastcall *)(void *);

        bool ReadEngineString(uintptr_t at, std::string *out) {
            __try {
                const char *text = *reinterpret_cast<const uint8_t *>(at + 0xF) ? *reinterpret_cast<const char *const *>(at) : reinterpret_cast<const char *>(at);
                if (!text) {
                    out->clear();
                    return true;
                }
                size_t n = 0;
                while (n < 512 && text[n]) {
                    ++n;
                }
                out->assign(text, n);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // The agent's graph list rewritten with ours: entries assigned in place (the game's string
        // assignment), entries past ours freed and the count lowered; a longer look moves the entries to
        // a larger array from the engine's heap (as the game's arrays grow: the strings moved bitwise,
        // the old array freed), the new entries empty strings first.
        int WriteLookList(uintptr_t agent, const std::vector<std::string> &parts) {
            const auto assign  = reinterpret_cast<StringAssign_t>(SDK::Addresses().EngineString_Assign);
            const auto release = reinterpret_cast<StringFree_t>(SDK::Addresses().EngineString_Free);
            if (!assign || !release || !SDK::Addresses().EngineHeap_Alloc || !SDK::Addresses().EngineHeap_Free) {
                return -1;
            }
            __try {
                SDK::EngineArray<SDK::EngineString> &list = SDK::C_Agent::From(agent)->GetLookList();
                auto *data     = reinterpret_cast<uintptr_t *>(&list.data);
                auto *count    = &list.count;
                auto *capacity = &list.capacity;
                if (!*data || *count == 0) {
                    return -1;
                }
                const uint32_t had  = *count;
                const uint32_t want = static_cast<uint32_t>(std::min<size_t>(parts.size(), 16));
                if (want > (*capacity & 0x7FFFFFFF)) {
                    if (*capacity & 0x80000000) {
                        return -3; // inline storage: not ours to move
                    }
                    auto *grown = static_cast<uint8_t *>(SDK::Call<void *(size_t)>(SDK::Addresses().EngineHeap_Alloc, want * kEngineString));
                    if (!grown) {
                        return -4;
                    }
                    std::memset(grown, 0, want * kEngineString);
                    std::memcpy(grown, reinterpret_cast<const void *>(*data), had * kEngineString);
                    SDK::Call<void(void *)>(SDK::Addresses().EngineHeap_Free, reinterpret_cast<void *>(*data));
                    *data     = reinterpret_cast<uintptr_t>(grown);
                    *capacity = want;
                }
                for (uint32_t i = 0; i < want; ++i) {
                    assign(reinterpret_cast<void *>(*data + i * kEngineString), parts[i].c_str());
                }
                for (uint32_t i = want; i < had; ++i) {
                    release(reinterpret_cast<void *>(*data + i * kEngineString));
                }
                *count = want;
                return static_cast<int>(want);
            }
            __except (AVATARMP_EXCEPT) {
                return -2;
            }
        }

        uint64_t __fastcall BuildVisual(uintptr_t agent) {
            EntityGuid guid;
            if (agent && ReadEntityGuid(agent, &guid)) {
                std::vector<std::string> parts;
                {
                    std::lock_guard lock(gLooksMutex);
                    for (auto &look : gLooks) {
                        if (look.guid == guid) {
                            parts           = look.parts;
                            look.builtAgent = agent;
                            break;
                        }
                    }
                }
                if (!parts.empty()) {
                    const int had   = static_cast<int>(ReadAgentLookParts(agent).size());
                    const int wrote = WriteLookList(agent, parts);
                    Core::Trace("look: agent %p (entity %016llx%016llx): %d of %zu parts written over %d", reinterpret_cast<void *>(agent), static_cast<unsigned long long>(guid.hi),
                                static_cast<unsigned long long>(guid.lo), wrote, parts.size(), had);
                }
            }
            return BuildVisual_original(agent);
        }

        bool HookBuildVisual() {
            static int state = 0; // 0 not tried, 1 hooked, 2 failed
            if (state == 0) {
                const uintptr_t target = SDK::Addresses().ClientAgent_BuildVisual;
                const bool ok = target != 0
                                && MH_CreateHook(reinterpret_cast<void *>(target), reinterpret_cast<LPVOID>(&BuildVisual), reinterpret_cast<void **>(&BuildVisual_original)) == MH_OK
                                && MH_EnableHook(reinterpret_cast<void *>(target)) == MH_OK;
                state = ok ? 1 : 2;
                Core::Trace("look: visual build %s", ok ? "hooked" : "NOT hooked (bytes differ or hook failed)");
            }
            return state == 1;
        }
    } // namespace

    bool ReadEntityGuid(uintptr_t agent, EntityGuid *out) {
        __try {
            const SDK::C_Entity *entity = SDK::C_Agent::From(agent)->GetEntity();
            if (!entity) {
                return false;
            }
            out->lo = entity->GetGuid().low;
            out->hi = entity->GetGuid().high;
            return out->lo || out->hi;
        }
        __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
    }

    std::vector<std::string> ExpandLookParts(const std::vector<std::string> &parts) {
        std::vector<std::string> out;
        bool hasBody = false;
        for (const auto &part : parts) {
            if (part.find('/') != std::string::npos) {
                out.push_back(part);
            }
            else if (part.rfind("human_character", 0) == 0) {
                out.push_back("blue/graph objects/character/" + part + ".mgraphobject+root+d");
            }
            else {
                out.push_back("blue/graph objects/gear/" + part + ".mgraphobject+d");
            }
            hasBody = hasBody || out.back().find("/character/") != std::string::npos;
        }
        if (!hasBody && !out.empty()) {
            out.insert(out.begin(), "blue/graph objects/character/human_character_01.mgraphobject+root+d");
        }
        return out;
    }

    bool SetEntityLook(const EntityGuid &guid, const std::vector<std::string> &parts) {
        if (!HookBuildVisual()) {
            return false;
        }
        std::lock_guard lock(gLooksMutex);
        gLooks.erase(std::remove_if(gLooks.begin(), gLooks.end(), [&](const Look &look) { return look.guid == guid; }), gLooks.end());
        if (!parts.empty()) {
            gLooks.push_back({guid, parts});
        }
        return true;
    }

    uintptr_t BuiltAgentOfEntity(const EntityGuid &guid) {
        std::lock_guard lock(gLooksMutex);
        for (const auto &look : gLooks) {
            if (look.guid == guid) {
                return look.builtAgent;
            }
        }
        return 0;
    }

    LookCatalog ScanLookCatalog() {
        static const std::string prefix = "blue/graph objects/gear/";
        std::set<std::string> names;
        MEMORY_BASIC_INFORMATION mbi {};
        std::vector<char> chunk(1 << 20);
        for (uintptr_t at = 0x10000; at < 0x7FF000000000ull && VirtualQuery(reinterpret_cast<void *>(at), &mbi, sizeof(mbi)); at = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize) {
            const DWORD prot = mbi.Protect & 0xFF;
            if (mbi.State != MEM_COMMIT || (mbi.Protect & PAGE_GUARD) || prot != PAGE_READWRITE || mbi.Type != MEM_PRIVATE) {
                continue;
            }
            const uintptr_t begin = reinterpret_cast<uintptr_t>(mbi.BaseAddress), end = begin + mbi.RegionSize;
            for (uintptr_t from = begin; from < end;) {
                const size_t want = static_cast<size_t>(std::min<uintptr_t>(chunk.size(), end - from));
                SIZE_T got       = 0;
                if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void *>(from), chunk.data(), want, &got) || got <= prefix.size()) {
                    break;
                }
                const char *b = chunk.data(), *e = b + got;
                for (const char *p = b;;) {
                    p = std::search(p, e, prefix.begin(), prefix.end());
                    if (p == e) {
                        break;
                    }
                    p += prefix.size();
                    const char *q = p;
                    while (q < e && q - p < 64 && (std::isalnum(static_cast<unsigned char>(*q)) || *q == '_')) {
                        ++q;
                    }
                    if (q + 13 <= e && std::memcmp(q, ".mgraphobject", 13) == 0 && q > p) {
                        names.emplace(p, q);
                    }
                }
                if (got < want || from + got >= end) {
                    break;
                }
                from += got - prefix.size() - 80; // overlap: a name across two chunks
            }
        }
        // With every part the game's human outfits draw (game/clothes_catalog.h), loaded or not yet. Only
        // those are taken beyond the resistance's own pieces: other loaded "cus_" graphs are the Na'vi
        // characters' bodies, and a human given one was never built (invisible, 2026-12-18).
        const std::vector<std::string> catalogParts = CatalogParts();
        const std::set<std::string> human(catalogParts.begin(), catalogParts.end());
        names.insert(catalogParts.begin(), catalogParts.end());
        static const char *const kTones[] = {"afr", "cau", "eas", "his", "mid", "sas"};
        auto starts = [](const std::string &s, const char *p) { return s.rfind(p, 0) == 0; };
        auto ends   = [](const std::string &s, const char *p) {
            const size_t n = std::strlen(p);
            return s.size() >= n && s.compare(s.size() - n, n, p) == 0;
        };
        LookCatalog out;
        for (const auto &name : names) {
            if (gUnbuildable.count(name)) {
                continue; // never built on our human (HumanLookFailed)
            }
            if (ends(name, "_f") || name.find("_f_") != std::string::npos) {
                continue; // female parts: not checked yet
            }
            if (starts(name, "g_rst_upperbody_")) {
                bool toned = false;
                for (const char *tone : kTones) {
                    toned = toned || name.find(std::string("_") + tone + "_m") != std::string::npos;
                }
                (toned ? out.skin : out.top).push_back(name);
            }
            else if (starts(name, "g_rst_lowerbody_") || (starts(name, "g_rda_tro_lowerbody_") && human.count(name))) {
                out.bottom.push_back(name);
            }
            else if (starts(name, "g_hmn_mask_") || (starts(name, "cus_") && ends(name, "_mask") && human.count(name))) {
                out.mask.push_back(name);
            }
            else if (starts(name, "hmn_hair_") || (starts(name, "cus_") && name.find("_hair") != std::string::npos && human.count(name))) {
                out.hair.push_back(name);
            }
            else if (human.count(name) && (name.find("tro_upperbody_") != std::string::npos || ((starts(name, "cus_") || starts(name, "res_cus_")) && (ends(name, "_gear") || ends(name, "_body"))))) {
                // RDA uniform tops (worn over build 01's skin by the game's soldiers), and the whole outfits
                // of the game's named characters: free of the build rule.
                out.top.push_back(name);
            }
        }
        return out;
    }

    std::vector<std::string> LookCatalogHeads() {
        std::vector<std::string> heads;
        for (const auto &part : CatalogParts()) {
            const bool female = (part.size() > 2 && part.compare(part.size() - 2, 2, "_f") == 0) || part.find("_f_") != std::string::npos;
            if (!female && !gUnbuildable.count(part) && (part.rfind("hmn_head_", 0) == 0 || (part.rfind("cus_", 0) == 0 && part.find("_head") != std::string::npos))) {
                heads.push_back(part);
            }
        }
        return heads;
    }

    namespace {
        bool ReadLookList(uintptr_t clientAgent, uintptr_t *data, uint32_t *count) {
            __try {
                const SDK::EngineArray<SDK::EngineString> &list = SDK::C_Agent::From(clientAgent)->GetLookList();
                *data                                           = SDK::AddressOf(list.data);
                *count                                          = list.count;
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }
    } // namespace

    std::vector<std::string> ReadAgentLookParts(uintptr_t clientAgent) {
        std::vector<std::string> parts;
        uintptr_t data = 0;
        uint32_t count = 0;
        if (!ReadLookList(clientAgent, &data, &count)) {
            return parts;
        }
        for (uint32_t i = 0; data && i < count && i < 32; ++i) {
            std::string text;
            if (ReadEngineString(data + i * kEngineString, &text)) {
                parts.push_back(text);
            }
        }
        return parts;
    }

    namespace {
        // The human the retarget was made and checked with. Played as the human player of
        // game/server_world.h (`s human on`): its server agent walks natively where the Na'vi goes (server
        // move orders), its replica is placed on the Na'vi and drawn with its own animation, the retarget
        // writing only the arms (the path checked on 2026-12-09/10; a plain NPC under a full retarget
        // showed the leg blade). The Na'vi is hidden once the human follows.
        constexpr const char *kHumanConfig = "human_resistance_male";

        bool gHumanUp       = false; // the human player exists
        bool gHumanAttached = false; // and follows the Na'vi
        std::string gHumanParts;     // what it wears
        // What it wears, as sent to the others (read by the core's replication).
        std::mutex gPublishedMutex;
        Shared::Entities::PlayerHumanLook gPublished;

        void Publish(const std::vector<std::string> &parts) {
            const auto look = Shared::Entities::PlayerHumanLook::FromParts(parts);
            {
                std::lock_guard lock(gPublishedMutex);
                gPublished = look;
            }
            // Kept for the next module: a reload takes our human down, the next one makes it again.
            std::string text;
            for (const auto &part : parts) {
                text += (text.empty() ? "" : " ") + part;
            }
            char *kept = nullptr;
            if (!text.empty() && (kept = static_cast<char *>(HeapAlloc(GetProcessHeap(), 0, text.size() + 1))) != nullptr) {
                std::memcpy(kept, text.c_str(), text.size() + 1);
            }
            if (void *old = reinterpret_cast<void *>(Keep::Get(Keep::Slot::HumanParts))) {
                Keep::Set(Keep::Slot::HumanParts, 0);
                HeapFree(GetProcessHeap(), 0, old);
            }
            Keep::Set(Keep::Slot::HumanParts, reinterpret_cast<uint64_t>(kept));
        }

        // Every gear name this game's loaded variant tables hold (main thread): a replicated look is
        // built only from names found here.
        std::set<std::string> gCatalog;
        double gCatalogAt = 0.0;
        int gCatalogScans = 0;

        void ScanCatalog() {
            const LookCatalog catalog = ScanLookCatalog();
            for (const auto *kind : {&catalog.skin, &catalog.top, &catalog.bottom, &catalog.mask, &catalog.hair}) {
                gCatalog.insert(kind->begin(), kind->end());
            }
            gCatalogAt = static_cast<double>(GetTickCount64()) / 1000.0;
            ++gCatalogScans;
            Core::Trace("human look: catalog scanned (%zu names, scan %d)", gCatalog.size(), gCatalogScans);
        }

        // Once the human's replica is built: the retarget on it (before the follow: the other order
        // records no client agent), the follow, the weapon in its hand, the human-sized capsule.
        // Not built in 8 s (a look builds in under half a second): some of the game's parts never build
        // on our human (cus_84_head, cus_100_head, 2026-12-18), and it stayed invisible.
        const char *AttachScript() {
            return "awaitbuilt human 8000\n"
                   "let hum_c ca\n"
                   "retarget hum_c local 0.72\n"
                   "s rfollow human me\n"
                   "retarget switch weaponhand on\n"
                   "capsule human on\n"
                   "humanlook ok\n"
                   "awaitbuilt-else\n"
                   "humanlook failed\n"
                   "#endawait\n";
        }
    } // namespace

    void PlayHumanWithLook(const std::vector<std::string> &chosen) {
        // A named character's outfit (cus_13_gear) is clothes only: without a head chosen, the head of
        // the game's NPC that wears it (none at all otherwise, 2026-12-18). Everything else is as chosen.
        std::vector<std::string> parts = chosen;
        const bool hasHead = std::any_of(chosen.begin(), chosen.end(), [](const std::string &p) { return p.find("_head") != std::string::npos; });
        for (const auto &part : chosen) {
            const bool named = (part.rfind("cus_", 0) == 0 || part.rfind("res_cus_", 0) == 0) && (part.find("_gear") != std::string::npos || part.find("_body") != std::string::npos);
            if (!named || hasHead) {
                continue;
            }
            for (const auto &piece : OutfitPartsFor(part, "cau")) {
                if (piece.find("_head") != std::string::npos) {
                    Core::Trace("human look: %s worn with its own head %s (none chosen)", part.c_str(), piece.c_str());
                    parts.push_back(piece);
                    break;
                }
            }
            break;
        }
        std::string list;
        for (const auto &part : parts) {
            list += " " + part;
        }
        gTrying = parts;
        // A form played (game/forms.h): its follow, capsule and camera let go, and the NPC made again as the human.
        const bool fromForm = YieldFormToHuman();
        if (gHumanUp && gHumanAttached && list == gHumanParts && !fromForm) {
            return;
        }
        // New clothes on a human already up: made again with them (the Na'vi stays hidden meanwhile).
        const bool respawn = (gHumanUp && list != gHumanParts) || fromForm;
        // The follow and the retarget let go of the old replica before it is taken down.
        std::string script;
        if (gHumanUp) {
            script += "s rfollow off\n"
                      "retarget off\n";
        }
        if (respawn) {
            script += "human respawn\n";
        }
        SetHumanPlayerLook(parts, false);
        SetHumanPlayer(true, kHumanConfig);
        Publish(parts);
        gHumanUp       = true;
        gHumanAttached = true;
        gHumanParts    = list;
        // The attach of a look played before and not built yet goes: this one replaces it at once (it
        // waited behind the other's wait, the human invisible meanwhile).
        Core::LiveConsole::ClearQueue();
        Core::LiveConsole::Submit(script + AttachScript());
        Core::Trace("human look: play as a human with%s%s", list.c_str(), respawn ? " (made again)" : "");
    }

    bool ReleaseHumanForForm() {
        if (!gHumanUp) {
            return false;
        }
        gHumanUp       = false;
        gHumanAttached = false;
        gHumanParts.clear();
        Publish({});
        Core::Trace("human look: a form takes over from the human");
        return true;
    }

    std::string PlayedHumanConfig() {
        return gHumanUp ? kHumanConfig : std::string();
    }

    Shared::Entities::PlayerHumanLook GetLocalHumanLook() {
        std::lock_guard lock(gPublishedMutex);
        return gPublished;
    }

    std::vector<std::string> KnownLookParts(const Shared::Entities::PlayerHumanLook &look) {
        std::vector<std::string> parts = look.Parts();
        const auto unknown = [&] {
            return std::any_of(parts.begin(), parts.end(), [](const std::string &part) { return gCatalog.count(part) == 0; });
        };
        if (parts.empty() || !unknown()) {
            return parts;
        }
        // Scanned once; again every 10 s while the tables are not loaded, and at most 3 times more,
        // 30 s apart, for names still unknown (a scan holds this thread about a second).
        const double now = static_cast<double>(GetTickCount64()) / 1000.0;
        if (gCatalogScans == 0 || (gCatalog.empty() && now - gCatalogAt > 10.0) || (gCatalogScans < 4 && now - gCatalogAt > 30.0)) {
            ScanCatalog();
        }
        if (unknown()) {
            static int traces = 0;
            if (traces++ < 8) {
                std::string list;
                for (const auto &part : parts) {
                    list += " " + part + (gCatalog.count(part) ? "" : "(?)");
                }
                Core::Trace("human look: a replicated look refused, names not in this game's catalog:%s", list.c_str());
            }
            return {};
        }
        return parts;
    }

    // Back to the Na'vi: the human goes (made again on the next Human.play, ~2.5 s).
    void HumanLookBuilt() {
        gLastBuilt = gTrying;
    }

    std::string HumanLookFailed() {
        std::string dropped;
        for (const auto &part : gTrying) {
            if (std::find(gLastBuilt.begin(), gLastBuilt.end(), part) == gLastBuilt.end()) {
                gUnbuildable.insert(part);
                dropped += " " + part;
            }
        }
        Core::Trace("human look: not built in time; left out from now on:%s; %s", dropped.empty() ? " (nothing new)" : dropped.c_str(),
            gLastBuilt.empty() ? "no look built before" : "the last look that built worn again");
        if (!gLastBuilt.empty() && gLastBuilt != gTrying) {
            const std::vector<std::string> back = gLastBuilt;
            PlayHumanWithLook(back);
        }
        return "not built:" + dropped;
    }

    void RestoreHumanAfterReload() {
        static bool checked = false;
        if (checked || gHumanUp) {
            checked = true;
            return;
        }
        LocalPlayerState local;
        if (!ReadLocalPlayer(local) || !local.entity) {
            return; // not in the world yet
        }
        checked              = true;
        const char *kept     = reinterpret_cast<const char *>(Keep::Get(Keep::Slot::HumanParts));
        std::vector<std::string> parts;
        std::string word;
        for (const char *c = kept; c && *c; ++c) {
            if (*c == ' ') {
                if (!word.empty()) {
                    parts.push_back(word);
                }
                word.clear();
            }
            else {
                word += *c;
            }
        }
        if (!word.empty()) {
            parts.push_back(word);
        }
        if (!parts.empty()) {
            Core::Trace("human look: the human played before the module reload made again (%zu parts)", parts.size());
            PlayHumanWithLook(parts);
        }
    }

    void StopHumanPlayer() {
        if (!gHumanUp) {
            return;
        }
        gHumanUp       = false;
        gHumanAttached = false;
        gHumanParts.clear();
        Publish({});
        Core::LiveConsole::Submit("s rfollow off\n"
                                  "retarget off\n"
                                  "capsule human off\n"
                                  "human off\n");
        Core::Trace("human look: back to the Na'vi");
    }
} // namespace AvatarMP::Game
