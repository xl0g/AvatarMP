#include <utils/safe_win32.h>

#include "guest_requests.h"

#include "appearance.h"
#include "patterns.h"
#include "toggles.h"
#include "core/crash.h"
#include "core/trace.h"

#include <cstring>
#include <mutex>
#include <vector>
#include <unordered_map>
#include <set>
#include <utility>

namespace AvatarMP::Game {
    namespace {
        uintptr_t gBase = 0;

        // What the dispatcher 0x142A73B80 hands a handler: who sent it, to whom, when.
        struct ReceiveContext {
            uint64_t source[2];
            uint64_t target[2];
            int64_t sendTime;
            int64_t localDelta;
            int64_t latency;
            int64_t extra;
            uint16_t sequence;
            uint16_t pad;
            uint32_t fromRemote;
            uint8_t flag;
            uint8_t pad2[7];
        };
        static_assert(sizeof(ReceiveContext) == 0x50);

        using MsgCreate_t   = uint8_t *(__fastcall *)(uintptr_t, uintptr_t);
        using MapFind_t     = int(__fastcall *)(uintptr_t, const uint16_t *);
        using Validate_t    = bool(__fastcall *)(uintptr_t, ReceiveContext *, uint8_t *);
        using Invoke_t      = void(__fastcall *)(void *, ReceiveContext *, uint8_t *);
        using Delete_t      = void(__fastcall *)(uint8_t *, int);
        using GrantVanity_t = void(__fastcall *)(uintptr_t, uintptr_t);

        MsgCreate_t gMsgCreate     = nullptr;
        MapFind_t gMapFind         = nullptr;
        Validate_t gValidate       = nullptr;
        GrantVanity_t gGrantVanity = nullptr;
        bool gResolved             = false;
        bool gUsable               = false;

        constexpr uintptr_t kOverrideMetaRva = 0x99A2310; // vanity override request (field +0x30: item type GUID)
        constexpr uintptr_t kClearOverrideMetaRva = 0x99A23B0; // clear one override key (field +0x30: u8 key; handler 0x140D0C600, guest_requests_looks.md)
        constexpr uintptr_t kEquipMetaRva    = 0x99A2220; // equip request (+0x30 instance GUID, +0x50 u8 equip)
        constexpr uintptr_t kDiscardMetaRva  = 0x99A20B0; // discard request (+0x30 instance GUID)
        constexpr uintptr_t kFacialMetaRva   = 0x99A0D30; // facial value request (+0x30 int type, +0x48 float)
        constexpr uintptr_t kGenderMetaRva   = 0x99A1668; // gender request (+0x30 u8 isMale, +0x48 int pronoun)


        bool Resolve() {
            if (gResolved) {
                return gUsable;
            }
            gResolved = true;
            gBase     = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
            auto check = [](const char *name, const char *pattern, uintptr_t rva) {
                const uintptr_t found = FindPattern(pattern);
                const bool ok         = found == gBase + rva;
                Core::Trace("requests: %s %s", name, ok ? "found" : "NOT where expected");
                return ok ? found : 0;
            };
            gMsgCreate   = reinterpret_cast<MsgCreate_t>(gBase + 0x2A7BD90); // a VMProtect stub: by address
            // (Its pattern is not unique: a twin comes first. Its bytes are checked where it is.)
            {
                const auto *at = reinterpret_cast<const uint8_t *>(gBase + 0x2A6AAB0);
                const bool ok  = std::memcmp(at, "\x48\x89\x5C\x24\x08\x57\x48\x83\xEC\x20\x83\x79\x08\x00\x48\x8B\xFA\x48\x8B\xD9\x74\x71", 22) == 0;
                Core::Trace("requests: handler map find %s", ok ? "found" : "NOT where expected");
                gMapFind = ok ? reinterpret_cast<MapFind_t>(gBase + 0x2A6AAB0) : nullptr;
            }
            gValidate    = reinterpret_cast<Validate_t>(check("validator", "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 8B 81 08", 0x2A604E0));
            gGrantVanity = reinterpret_cast<GrantVanity_t>(check("GrantVanity", "48 89 5C 24 20 48 89 4C 24 08 55 56 57 41 54 41 55 41 56 41 57 48 8D 6C 24 F0 48 81 EC 10 01 00 00 4C 8B EA", 0xD08D80));
            gUsable      = gMapFind && gValidate && gGrantVanity;
            return gUsable;
        }

        // Builds the request, has it dispatched as if the character's own client sent it, deletes it.
        // -1 could not be made, 0 no handler or refused by a validator, 1 handled, -3 crashed.
        template <class Fill>
        int Inject(uintptr_t agent, uintptr_t metaRva, Fill fill) {
            __try {
                const uintptr_t rep  = *reinterpret_cast<const uintptr_t *>(agent + 0x7A8);
                const uintptr_t meta = *reinterpret_cast<const uintptr_t *>(gBase + metaRva);
                if (!rep || !meta) {
                    return -1;
                }
                uint8_t *msg = gMsgCreate(rep, meta);
                if (!msg) {
                    return -1;
                }
                fill(msg);
                ReceiveContext ctx {};
                std::memcpy(ctx.source, reinterpret_cast<const void *>(rep + 0x2F8), 16);
                std::memcpy(ctx.target, reinterpret_cast<const void *>(rep + 0x2F8), 16);
                ctx.sendTime   = *reinterpret_cast<const int64_t *>(rep + 0x320);
                ctx.extra      = *reinterpret_cast<const int64_t *>(rep + 0x328);
                ctx.fromRemote = 1;
                int result     = 0;
                if (gValidate(rep, &ctx, msg)) {
                    const int index = gMapFind(rep + 0xA0, reinterpret_cast<const uint16_t *>(meta + 0xD4));
                    if (index != -1) {
                        void *handler = *reinterpret_cast<void **>(*reinterpret_cast<const uintptr_t *>(rep + 0xA0) + 8 + static_cast<uintptr_t>(index) * 0x10);
                        reinterpret_cast<Invoke_t>((*reinterpret_cast<void ***>(handler))[0])(handler, &ctx, msg);
                        result = 1;
                    }
                }
                reinterpret_cast<Delete_t>((*reinterpret_cast<void ***>(msg))[0])(msg, 1);
                return result;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return -3;
            }
        }

        int Equip(uintptr_t agent, const uint8_t *iid, bool on) {
            return Inject(agent, kEquipMetaRva, [iid, on](uint8_t *msg) {
                std::memcpy(msg + 0x30, iid, 16);
                msg[0x50] = on ? 1 : 0;
            });
        }

        int Discard(uintptr_t agent, const uint8_t *iid) {
            return Inject(agent, kDiscardMetaRva, [iid](uint8_t *msg) {
                std::memcpy(msg + 0x30, iid, 16);
            });
        }


        int ReadPronoun(uintptr_t agent) {
            __try {
                return *reinterpret_cast<const int *>(agent + 0x208);
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return 0;
            }
        }

        bool Grant(uintptr_t agent, uintptr_t type) {
            __try {
                const uintptr_t s = *reinterpret_cast<const uintptr_t *>(agent + 0x1F8);
                if (!s) {
                    return false;
                }
                gGrantVanity(s, type);
                return true;
            }
            __except (EXCEPTION_EXECUTE_HANDLER) {
                return false;
            }
        }

        // Gear pieces we made per character, kept until they are no longer worn: then thrown away
        // (an item not worn is only told to its owner, our fake client, never to observers).
        struct Made {
            uintptr_t item;
            uint8_t iid[16];
        };
        std::mutex gMadeMutex;
        std::unordered_map<uintptr_t, std::vector<Made>> gMade;

        // Vanity unlocks given per character (granted once).
        std::mutex gGrantedMutex;
        std::set<std::pair<uintptr_t, uintptr_t>> gGranted;
    } // namespace

    std::string RequestGear(uintptr_t agent, const Shared::Entities::PlayerLook &previous, const Shared::Entities::PlayerLook &look) {
        Core::Crumb("guest request gear", agent);
        if (!gToggleLookRequests.load() || !agent || !Resolve()) {
            return {};
        }
        int requested = 0, failed = 0, thrown = 0;
        {
            // Our earlier pieces no longer worn: out of the pouch first, to leave it room.
            std::lock_guard lock(gMadeMutex);
            auto &made = gMade[agent];
            for (auto it = made.begin(); it != made.end();) {
                if (!IsItemWorn(agent, it->item) && Discard(agent, it->iid) == 1) {
                    ++thrown;
                    it = made.erase(it);
                }
                else {
                    ++it;
                }
            }
        }
        for (uint8_t i = 0; i < look.itemCount && i < Shared::Entities::PlayerLook::kMaxItems; ++i) {
            if (!IsGearBase(look.items[i])) {
                continue;
            }
            bool had = false;
            for (uint8_t j = 0; j < previous.itemCount && j < Shared::Entities::PlayerLook::kMaxItems; ++j) {
                had = had || std::memcmp(previous.items[j], look.items[i], 16) == 0;
            }
            if (had) {
                continue;
            }
            uint8_t iid[16] {};
            int error = 0;
            // (No room: left as it is. Taking the worn piece off and throwing it away to make room
            // crashed the observer, who deleted a piece still drawn, 2026-11-20. The characters'
            // gear pouches have room instead: player_clone.cpp LiftGearSlotLimit.)
            const uintptr_t piece = MakeGearPiece(agent, look.items[i], iid, &error);
            if (error == -23) {
                // No room (one piece per slot): the worn piece modified in place, as at the crafting
                // bench (observers get the unequip/equip pair, nothing worn is deleted for them).
                // (The replaced piece may be one we made: those are forgotten, never read again.)
                {
                    std::lock_guard lock(gMadeMutex);
                    gMade[agent].clear();
                }
                const int replaced = ReplaceWornGear(agent, look.items[i]);
                if (replaced == 0) {
                    ++requested;
                }
                else {
                    ++failed;
                    Core::Trace("requests: worn gear piece of %p not replaced (%d)", reinterpret_cast<void *>(agent), replaced);
                }
                continue;
            }
            if (error) {
                ++failed;
                std::string name = "?";
                for (const auto &item : GetCatalog()) {
                    if (std::memcmp(item.guid, look.items[i], 16) == 0) {
                        name = item.name;
                        break;
                    }
                }
                Core::Trace("requests: gear piece %s for %p not made (%d)", name.c_str(), reinterpret_cast<void *>(agent), error);
                continue;
            }
            const int result = Equip(agent, iid, true);
            {
                std::lock_guard lock(gMadeMutex);
                Made made {piece, {}};
                std::memcpy(made.iid, iid, 16);
                gMade[agent].push_back(made);
            }
            if (result == 1) {
                ++requested;
            }
            else {
                ++failed;
                Core::Trace("requests: equip request on %p: %s", reinterpret_cast<void *>(agent), result == -3 ? "CRASHED (caught)" : (result == 0 ? "no handler or refused" : "could not be made"));
            }
        }
        char report[112];
        std::snprintf(report, sizeof(report), "%d gear pieces requested, %d failed, %d old ones thrown away", requested, failed, thrown);
        return report;
    }

    std::string RequestFeatures(uintptr_t agent, const Shared::Entities::PlayerLook &previous, const Shared::Entities::PlayerLook &look) {
        Core::Crumb("guest request features", agent);
        if (!gToggleLookRequests.load() || !agent || !Resolve()) {
            return {};
        }
        int requested = 0, already = 0, failed = 0;
        for (uint8_t i = 0; i < look.itemCount && i < Shared::Entities::PlayerLook::kMaxItems; ++i) {
            if (CatalogKind(look.items[i]) != 11) {
                continue;
            }
            bool had = false;
            for (uint8_t j = 0; j < previous.itemCount && j < Shared::Entities::PlayerLook::kMaxItems; ++j) {
                had = had || std::memcmp(previous.items[j], look.items[i], 16) == 0;
            }
            if (had) {
                continue;
            }
            uint8_t iid[16] {};
            bool worn = false;
            if (!OwnItem(agent, look.items[i], iid, &worn)) {
                ++failed;
                continue;
            }
            if (worn) {
                ++already;
                continue;
            }
            if (Equip(agent, iid, true) == 1) {
                ++requested;
            }
            else {
                ++failed;
            }
        }
        // The face: one request per changed slider (the gender stays: even the game rebuilds the
        // whole body for that).
        int faces = 0;
        for (int t = 0; t < 18; ++t) {
            if (!previous.known || previous.facial[t] != look.facial[t]) {
                const float value = look.facial[t];
                if (Inject(agent, kFacialMetaRva, [t, value](uint8_t *msg) {
                        *reinterpret_cast<int *>(msg + 0x30)   = t;
                        *reinterpret_cast<float *>(msg + 0x48) = value;
                    }) == 1) {
                    ++faces;
                }
            }
        }
        char report[112];
        std::snprintf(report, sizeof(report), "%d features requested, %d already worn, %d failed, %d face values", requested, already, failed, faces);
        return report;
    }

    std::string RequestGender(uintptr_t agent, bool isMale) {
        Core::Crumb("guest request gender", agent);
        if (!gToggleLookRequests.load() || !agent || !Resolve()) {
            return {};
        }
        const int pronoun = ReadPronoun(agent); // kept as it is
        const int result = Inject(agent, kGenderMetaRva, [isMale, pronoun](uint8_t *msg) {
            msg[0x30]                             = isMale ? 1 : 0;
            *reinterpret_cast<int *>(msg + 0x48) = pronoun;
        });
        return result == 1 ? "gender requested" : (result == -3 ? "gender request CRASHED (caught)" : "gender request refused");
    }

    std::string RequestOutfit(uintptr_t agent, const Shared::Entities::PlayerLook &look) {
        Core::Crumb("guest request outfit", agent);
        if (!gToggleLookRequests.load() || !agent || !Resolve()) {
            return {};
        }
        const auto catalog = GetCatalog();
        int requested = 0, granted = 0, failed = 0;
        for (uint8_t i = 0; i < look.itemCount && i < Shared::Entities::PlayerLook::kMaxItems; ++i) {
            bool outfit = false;
            for (const auto &item : catalog) {
                if (std::memcmp(item.guid, look.items[i], 16) == 0) {
                    outfit = item.overrideKey >= 0;
                    break;
                }
            }
            if (!outfit) {
                continue;
            }
            const uintptr_t type = FindItemType(look.items[i]);
            if (!type) {
                ++failed;
                continue;
            }
            {
                std::lock_guard lock(gGrantedMutex);
                if (gGranted.insert({agent, type}).second) {
                    if (!Grant(agent, type)) {
                        ++failed;
                        Core::Trace("requests: unlocking an outfit piece on %p CRASHED (caught)", reinterpret_cast<void *>(agent));
                        continue;
                    }
                    ++granted;
                }
            }
            const uint8_t *guid = look.items[i];
            const int result    = Inject(agent, kOverrideMetaRva, [guid](uint8_t *msg) {
                std::memcpy(msg + 0x30, guid, 16);
            });
            if (result == 1) {
                ++requested;
            }
            else {
                ++failed;
                Core::Trace("requests: outfit piece request on %p: %s", reinterpret_cast<void *>(agent), result == -3 ? "CRASHED (caught)" : (result == 0 ? "no handler or refused" : "could not be made"));
            }
        }
        char report[96];
        std::snprintf(report, sizeof(report), "%d outfit pieces requested, %d unlocked, %d failed", requested, granted, failed);
        return report;
    }

    std::string ClearRemovedOutfit(uintptr_t agent, const Shared::Entities::PlayerLook &previous, const Shared::Entities::PlayerLook &look) {
        Core::Crumb("guest clear outfit", agent);
        if (!gToggleLookRequests.load() || !agent || !Resolve()) {
            return {};
        }
        const auto catalog = GetCatalog();
        const auto keysOf  = [&catalog](const Shared::Entities::PlayerLook &of) {
            uint32_t keys = 0;
            for (uint8_t i = 0; i < of.itemCount && i < Shared::Entities::PlayerLook::kMaxItems; ++i) {
                for (const auto &item : catalog) {
                    if (std::memcmp(item.guid, of.items[i], 16) == 0) {
                        if (item.overrideKey >= 1 && item.overrideKey < 32) {
                            keys |= 1u << item.overrideKey;
                        }
                        break;
                    }
                }
            }
            return keys;
        };
        // Keys the previous look had and this one has not: the piece would stay drawn otherwise.
        const uint32_t removed = keysOf(previous) & ~keysOf(look);
        int cleared = 0, failed = 0;
        for (uint8_t key = 1; key < 32; ++key) {
            if (!(removed & (1u << key))) {
                continue;
            }
            const int result = Inject(agent, kClearOverrideMetaRva, [key](uint8_t *msg) {
                msg[0x30] = key;
            });
            if (result == 1) {
                ++cleared;
            }
            else {
                ++failed;
                Core::Trace("requests: clearing outfit key %u on %p: %s", key, reinterpret_cast<void *>(agent), result == -3 ? "CRASHED (caught)" : (result == 0 ? "no handler or refused" : "could not be made"));
            }
        }
        char report[64];
        std::snprintf(report, sizeof(report), "%d outfit pieces taken off, %d failed", cleared, failed);
        return report;
    }

    void ForgetRequests(uintptr_t agent) {
        {
            std::lock_guard lock(gMadeMutex);
            gMade.erase(agent);
        }
        std::lock_guard lock(gGrantedMutex);
        for (auto it = gGranted.begin(); it != gGranted.end();) {
            it = it->first == agent ? gGranted.erase(it) : std::next(it);
        }
    }
} // namespace AvatarMP::Game
