#include <utils/safe_win32.h>

#include "emotes.h"

#include "local_player.h"
#include "player_clone.h"

#include "core/trace.h"
#include "sdk/agent.h"
#include "sdk/call.h"
#include "sdk/guard.h"
#include "sdk/patterns.h"
#include "sdk/shared_data.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <map>

namespace AvatarMP::Game {
    namespace {
        SDK::C_EmoteDatabase *Database() {
            SDK::C_EmoteDatabase *db = nullptr;
            for (const uintptr_t slot : {SDK::Addresses().ClientRealm, SDK::Addresses().ServerRealm}) {
                if (!slot || db) {
                    continue;
                }
                SDK::Try([&] {
                    if (const auto *shared = *reinterpret_cast<SDK::C_SharedData *const *>(slot)) {
                        db = shared->GetEmotes();
                    }
                });
            }
            return db;
        }

        void CopyText(char (&to)[128], const char *from) {
            to[0] = 0;
            if (from) {
                strncpy_s(to, from, _TRUNCATE);
            }
        }

        SDK::C_EmoteComponent *ComponentOf(uintptr_t agent, bool *local) {
            SDK::C_EmoteComponent *component = nullptr;
            uintptr_t vtable                 = 0;
            SDK::Try([&] {
                component = SDK::C_Agent::From(agent)->GetEmotes();
                vtable    = component ? SDK::VtableOf(SDK::AddressOf(component)) : 0;
            });
            const auto &a = SDK::Addresses();
            if (!component || !vtable || (vtable != a.LocalEmotes_Vtable && vtable != a.RemoteEmotes_Vtable)) {
                return nullptr;
            }
            if (local) {
                *local = vtable == a.LocalEmotes_Vtable;
            }
            return component;
        }
    } // namespace

    std::vector<EmoteInfo> ListEmotes() {
        std::vector<EmoteInfo> list;
        SDK::C_EmoteDatabase *db = Database();
        uint32_t count           = 0;
        if (!db || !SDK::Try([&] { count = db->GetCount(); })) {
            return list;
        }
        count = count > 4096 ? 4096 : count;
        list.reserve(count);
        for (uint32_t i = 0; i < count; ++i) {
            EmoteInfo info;
            char name[128] {}, image[128] {};
            const bool ok = SDK::Try([&] {
                const SDK::S_EmoteItem &item = db->GetItem(i);
                info.guid                    = item.guid;
                if (const SDK::C_EmoteEntry *entry = item.pEntry) {
                    info.category      = entry->GetCategory();
                    info.animationType = entry->GetAnimationType();
                    info.camera        = entry->UsesEmoteCamera();
                    for (int k = 0; k < 3; ++k) {
                        info.kinds[k] = entry->GetCharacterKind(k);
                    }
                    CopyText(name, entry->GetName());
                    CopyText(image, entry->GetImage());
                }
            });
            if (!ok) {
                continue;
            }
            info.name  = name;
            info.image = image;
            list.push_back(std::move(info));
        }
        return list;
    }

    int FindEmote(const std::vector<EmoteInfo> &list, const std::string &wanted) {
        auto key = [](const std::string &text) {
            std::string out;
            for (const char c : text) {
                if (std::isalnum(static_cast<unsigned char>(c))) {
                    out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
            }
            return out;
        };
        auto fileName = [](const std::string &path) {
            const size_t slash = path.find_last_of("/\\");
            std::string name   = slash == std::string::npos ? path : path.substr(slash + 1);
            const size_t dot   = name.find('.');
            return dot == std::string::npos ? name : name.substr(0, dot);
        };
        const std::string k = key(wanted);
        if (k.empty()) {
            return -1;
        }
        if (std::all_of(k.begin(), k.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); })) {
            const size_t n = std::strtoul(k.c_str(), nullptr, 10);
            return n < list.size() ? static_cast<int>(n) : -1;
        }
        for (size_t i = 0; i < list.size(); ++i) {
            if (key(list[i].name) == k || key(fileName(list[i].image)) == k) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    EmoteState ReadEmoteState(uintptr_t agent) {
        EmoteState state;
        bool local                         = false;
        SDK::C_EmoteComponent *component   = agent ? ComponentOf(agent, &local) : nullptr;
        if (!component) {
            return state;
        }
        state.found = SDK::Try([&] {
            state.playing = component->IsPlaying();
            state.current = component->GetCurrent();
            if (local) {
                state.looping = component->IsLooping();
                state.owned   = component->GetOwnedCount();
            }
        });
        state.local = local;
        return state;
    }

    bool PlayLocalEmote(uintptr_t localAgent, const SDK::Guid &guid, bool loop) {
        bool local                       = false;
        SDK::C_EmoteComponent *component = localAgent ? ComponentOf(localAgent, &local) : nullptr;
        if (!component || !local || !SDK::Addresses().Emote_PlayLocal) {
            return false;
        }
        const SDK::Guid wanted = guid;
        const bool called      = SDK::Try([&] { SDK::Call<void(uintptr_t, const SDK::Guid *, bool)>(SDK::Addresses().Emote_PlayLocal, SDK::AddressOf(component), &wanted, loop); });
        Core::Trace("emotes: play %016llX%016llX%s: %s", wanted.high, wanted.low, loop ? " (loop)" : "", called ? "called" : "FAULTED");
        return called;
    }

    bool StopLocalEmote(uintptr_t localAgent) {
        bool local                       = false;
        SDK::C_EmoteComponent *component = localAgent ? ComponentOf(localAgent, &local) : nullptr;
        if (!component || !local || !SDK::Addresses().Emote_StopLocal) {
            return false;
        }
        return SDK::Try([&] { SDK::Call<void(uintptr_t, bool)>(SDK::Addresses().Emote_StopLocal, SDK::AddressOf(component), false); });
    }

    namespace {
        struct LocalEmote {
            SDK::Guid last {};
            uint8_t start = 0;
        } gLocalEmote;

        // A remote player's emote as this game last played it on their character.
        struct RemoteEmote {
            uintptr_t replica = 0;
            Shared::Entities::PlayerEmote applied {};
            ULONGLONG retryAt = 0;
            int refused       = 0;
        };
        std::map<uint64_t, RemoteEmote> gRemoteEmotes;

        bool IsNull(const SDK::Guid &g) {
            return !g.low && !g.high;
        }
    } // namespace

    Shared::Entities::PlayerEmote GetLocalEmote() {
        Shared::Entities::PlayerEmote emote;
        LocalPlayerState local;
        if (!ReadLocalPlayer(local) || !local.entity) {
            return emote;
        }
        const EmoteState state = ReadEmoteState(local.entity);
        if (!state.found || !state.local) {
            return emote;
        }
        if (!IsNull(state.current) && (state.current.low != gLocalEmote.last.low || state.current.high != gLocalEmote.last.high)) {
            ++gLocalEmote.start;
        }
        gLocalEmote.last = state.current;
        if (IsNull(state.current)) {
            return emote;
        }
        emote.low   = state.current.low;
        emote.high  = state.current.high;
        emote.loop  = state.looping ? 1 : 0;
        emote.start = gLocalEmote.start;
        return emote;
    }

    void SetNativeEmotes(std::vector<std::pair<uint64_t, Shared::Entities::PlayerEmote>> emotes) {
        const auto &a = SDK::Addresses();
        if (!a.Emote_Play || !a.Emote_Stop) {
            return;
        }
        std::map<uint64_t, Shared::Entities::PlayerEmote> wanted;
        for (auto &[playerId, emote] : emotes) {
            wanted[playerId] = emote;
        }
        // Players gone, or no longer emoting with nothing played here: forgotten.
        for (auto it = gRemoteEmotes.begin(); it != gRemoteEmotes.end();) {
            const auto w = wanted.find(it->first);
            it           = (w == wanted.end() || (!w->second.Playing() && !it->second.applied.Playing())) ? gRemoteEmotes.erase(it) : std::next(it);
        }
        const ULONGLONG now = GetTickCount64();
        for (const auto &[playerId, emote] : wanted) {
            if (!emote.Playing() && !gRemoteEmotes.count(playerId)) {
                continue;
            }
            uint64_t age            = 0;
            const uintptr_t replica = ReplicaOfPlayer(playerId, &age);
            RemoteEmote &r          = gRemoteEmotes[playerId];
            if (replica != r.replica) {
                // Another character for that player (respawned, streamed in again): nothing played on it yet.
                r = RemoteEmote {};
                r.replica = replica;
            }
            bool local                       = true;
            SDK::C_EmoteComponent *component = replica ? ComponentOf(replica, &local) : nullptr;
            if (!component || local) {
                continue;
            }
            const EmoteState state = ReadEmoteState(replica);
            if (!emote.Playing()) {
                if (state.playing) {
                    SDK::Try([&] { SDK::Call<void(uintptr_t, bool)>(a.Emote_Stop, SDK::AddressOf(component), true); });
                    Core::Trace("emotes: player %llu stopped: stopped on %p", static_cast<unsigned long long>(playerId), reinterpret_cast<void *>(replica));
                }
                r.applied = {};
                continue;
            }
            const bool changed = !(emote == r.applied);
            const bool again   = !changed && emote.loop && !state.playing;
            if ((!changed && !again) || now < r.retryAt) {
                continue;
            }
            const SDK::Guid guid {emote.low, emote.high};
            bool played = false;
            SDK::Try([&] { played = SDK::Call<bool(uintptr_t, const SDK::Guid *)>(a.Emote_Play, SDK::AddressOf(component), &guid); });
            r.applied = emote;
            r.retryAt = now + (played ? 300 : 1000);
            r.refused = played ? 0 : r.refused + 1;
            if (changed || (!played && r.refused <= 5)) {
                Core::Trace("emotes: player %llu plays %016llX%016llX%s on %p: %s", static_cast<unsigned long long>(playerId), static_cast<unsigned long long>(guid.high), static_cast<unsigned long long>(guid.low), emote.loop ? " (loop)" : "",
                    reinterpret_cast<void *>(replica), played ? "playing" : "refused by the game");
            }
            if (!played && r.refused < 5) {
                // Refused (its cooldown, a state it cannot emote in): asked again shortly.
                r.applied = {};
            }
        }
    }
} // namespace AvatarMP::Game
