#include <utils/safe_win32.h>

#include "human_look.h"

#include "core/crash.h"
#include "core/live_console.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <cctype>
#include <set>
#include <cstring>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        // docs/re/human_looks.md
        constexpr uintptr_t kBuildVisualRva  = 0x37A6D40; // client agent: build its visual (rig + dresser + graph list)
        constexpr uintptr_t kStringAssignRva = 0x3299580; // (engine string*, const char*)
        constexpr uintptr_t kStringFreeRva   = 0x3296FD0; // (engine string*)
        constexpr uintptr_t kAllocRva        = 0x007CB70; // (size): the engine's heap, as its arrays grow
        constexpr uintptr_t kFreeRva         = 0x007CB90; // (pointer)
        constexpr uintptr_t kAgentEntity     = 0x28;      // entity object; its GUID at +0x18 (16 bytes)
        constexpr uintptr_t kEntityGuid      = 0x18;
        constexpr uintptr_t kAgentLookList   = 0xAE8;     // {engine string* data; u32 count; u32 capacity}
        constexpr size_t kEngineString       = 0x10;      // char* (heap, flag byte +0xF set) or inline chars

        uintptr_t Base() {
            static const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            return base;
        }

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
        using Alloc_t                      = void *(__fastcall *)(size_t);
        using Free_t                       = void(__fastcall *)(void *);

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
            const auto assign  = reinterpret_cast<StringAssign_t>(Base() + kStringAssignRva);
            const auto release = reinterpret_cast<StringFree_t>(Base() + kStringFreeRva);
            __try {
                auto *data     = reinterpret_cast<uintptr_t *>(agent + kAgentLookList);
                auto *count    = reinterpret_cast<uint32_t *>(agent + kAgentLookList + 8);
                auto *capacity = reinterpret_cast<uint32_t *>(agent + kAgentLookList + 12);
                if (!*data || *count == 0) {
                    return -1;
                }
                const uint32_t had  = *count;
                const uint32_t want = static_cast<uint32_t>(std::min<size_t>(parts.size(), 16));
                if (want > (*capacity & 0x7FFFFFFF)) {
                    if (*capacity & 0x80000000) {
                        return -3; // inline storage: not ours to move
                    }
                    auto *grown = static_cast<uint8_t *>(reinterpret_cast<Alloc_t>(Base() + kAllocRva)(want * kEngineString));
                    if (!grown) {
                        return -4;
                    }
                    std::memset(grown, 0, want * kEngineString);
                    std::memcpy(grown, reinterpret_cast<const void *>(*data), had * kEngineString);
                    reinterpret_cast<Free_t>(Base() + kFreeRva)(reinterpret_cast<void *>(*data));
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
                const uintptr_t target = Base() + kBuildVisualRva;
                // push rbp; push rdi; lea rbp,[rsp-268h]; sub rsp,368h
                const bool ok = std::memcmp(reinterpret_cast<const void *>(target), "\x40\x55\x57\x48\x8D\xAC\x24\x98\xFD\xFF\xFF\x48\x81\xEC\x68\x03", 16) == 0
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
            const uintptr_t entity = *reinterpret_cast<const uintptr_t *>(agent + kAgentEntity);
            if (!entity) {
                return false;
            }
            out->lo = *reinterpret_cast<const uint64_t *>(entity + kEntityGuid);
            out->hi = *reinterpret_cast<const uint64_t *>(entity + kEntityGuid + 8);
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
        static const char *const kTones[] = {"afr", "cau", "eas", "his", "mid", "sas"};
        auto starts = [](const std::string &s, const char *p) { return s.rfind(p, 0) == 0; };
        auto ends   = [](const std::string &s, const char *p) {
            const size_t n = std::strlen(p);
            return s.size() >= n && s.compare(s.size() - n, n, p) == 0;
        };
        LookCatalog out;
        for (const auto &name : names) {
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
            else if (starts(name, "g_rst_lowerbody_")) {
                out.bottom.push_back(name);
            }
            else if (starts(name, "g_hmn_mask_")) {
                out.mask.push_back(name);
            }
            else if (starts(name, "hmn_hair_")) {
                out.hair.push_back(name);
            }
        }
        return out;
    }

    namespace {
        bool ReadLookList(uintptr_t clientAgent, uintptr_t *data, uint32_t *count) {
            __try {
                *data  = *reinterpret_cast<const uintptr_t *>(clientAgent + kAgentLookList);
                *count = *reinterpret_cast<const uint32_t *>(clientAgent + kAgentLookList + 8);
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
        // The human the retarget was made and checked with (its server controller is a plain NPC's;
        // the mechanic's has no phantom component where DisablePhantoms reads it). Its 4-part list
        // grows to the look's.
        constexpr const char *kHumanConfig = "human_resistance_male";

        std::string TeardownScript() {
            return "s rfollow off\n"
                   "retarget off\n"
                   "s unnpc hum_r\n";
        }

        bool gHumanUp       = false; // a human of ours exists (hum_r record, hum_a agent, hum_c its replica)
        bool gHumanAttached = false; // and follows the Na'vi (else it is hidden where it was left)
        std::string gHumanParts;     // what it wears
    } // namespace

    void PlayHumanWithLook(const std::vector<std::string> &parts) {
        std::string list;
        for (const auto &part : parts) {
            list += " " + part;
        }
        // The same human, left hidden by StopHumanPlayer: shown and followed again at once.
        if (gHumanUp && !gHumanAttached && list == gHumanParts) {
            gHumanAttached = true;
            Core::LiveConsole::Submit("visible hum_c on\n"
                                      "retarget hum_c local 0.72\n"
                                      "s rfollow hum_a me\n");
            Core::Trace("human look: the human back (same clothes)");
            return;
        }
        // A human already up (new clothes): the new one is made while the old one stays, the follow and
        // the retarget move over to it, then the old one goes. The Na'vi is never shown in between.
        const bool swap    = gHumanUp;
        std::string script = swap ? std::string("s let hum_o hum_r\n") : TeardownScript();
        script += std::string("s npc ") + kHumanConfig + "\n";
        script += "s look set npca" + list + "\n"; // same server tick: before the client builds the replica
        script += "s let hum_r npcr\n"
                  "s let hum_a npca\n"
                  // Its replica takes from a few frames to seconds (more while the world loads): only then
                  // is the retarget put on it and the Na'vi hidden (a fixed wait left us invisible).
                  "awaitbuilt hum_a 20000\n"
                  "let hum_c ca\n"
                  "retarget hum_c local 0.72\n"
                  "s rfollow hum_a me\n";
        if (swap) {
            script += "s unnpc hum_o\n";
        }
        // Never built: that one goes, the old one (if any) stays ours.
        script += "awaitbuilt-else\n"
                  "s unnpc hum_r\n";
        if (swap) {
            script += "s let hum_r hum_o\n";
        }
        script += "#endawait\n";
        gHumanUp       = true;
        gHumanAttached = true;
        gHumanParts    = list;
        Core::LiveConsole::Submit(script);
        Core::Trace("human look: play as a human with%s", list.c_str());
    }

    // Back to the Na'vi at once: the human is let go and hidden, not taken down, so that the same human
    // comes back at once (the creator's Na'vi / Human switch); new clothes swap it as above.
    void StopHumanPlayer() {
        if (!gHumanUp || !gHumanAttached) {
            return;
        }
        gHumanAttached = false;
        Core::LiveConsole::Submit("s rfollow off\n"
                                  "retarget off\n"
                                  "visible hum_c off\n");
        Core::Trace("human look: back to the Na'vi");
    }
} // namespace AvatarMP::Game
