#include <utils/safe_win32.h>

#include "emotes.h"

#include "core/trace.h"
#include "sdk/agent.h"
#include "sdk/call.h"
#include "sdk/guard.h"
#include "sdk/patterns.h"

#include <cstring>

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
} // namespace AvatarMP::Game
