#include <utils/safe_win32.h>

#include "human_look.h"

#include "core/crash.h"
#include "core/trace.h"

#include <MinHook.h>

#include <algorithm>
#include <cstring>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        // docs/re/human_looks.md
        constexpr uintptr_t kBuildVisualRva  = 0x37A6D60; // client agent: build its visual (rig + dresser + graph list)
        constexpr uintptr_t kStringAssignRva = 0x3299560; // (engine string*, const char*)
        constexpr uintptr_t kStringFreeRva   = 0x3296FB0; // (engine string*)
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
        // assignment), entries past ours freed and the count lowered. The list is never grown.
        int WriteLookList(uintptr_t agent, const std::vector<std::string> &parts) {
            const auto assign = reinterpret_cast<StringAssign_t>(Base() + kStringAssignRva);
            const auto release = reinterpret_cast<StringFree_t>(Base() + kStringFreeRva);
            __try {
                const uintptr_t data = *reinterpret_cast<const uintptr_t *>(agent + kAgentLookList);
                auto *count          = reinterpret_cast<uint32_t *>(agent + kAgentLookList + 8);
                if (!data || *count == 0) {
                    return -1;
                }
                const uint32_t had = *count;
                const uint32_t n   = std::min<uint32_t>(had, static_cast<uint32_t>(parts.size()));
                for (uint32_t i = 0; i < n; ++i) {
                    assign(reinterpret_cast<void *>(data + i * kEngineString), parts[i].c_str());
                }
                for (uint32_t i = n; i < had; ++i) {
                    release(reinterpret_cast<void *>(data + i * kEngineString));
                }
                *count = n;
                return static_cast<int>(n);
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
                    for (const auto &look : gLooks) {
                        if (look.guid == guid) {
                            parts = look.parts;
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
} // namespace AvatarMP::Game
