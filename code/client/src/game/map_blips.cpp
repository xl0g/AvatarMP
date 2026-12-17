#include <utils/safe_win32.h>

#include "map_blips.h"

#include "keep_store.h"
#include "local_player.h"
#include "player_clone.h"

#include "core/trace.h"
#include "sdk/agent.h"
#include "sdk/call.h"
#include "sdk/guard.h"
#include "sdk/map_reference.h"
#include "sdk/patterns.h"
#include "sdk/world.h"

#include <cstring>
#include <map>
#include <mutex>

namespace AvatarMP::Game {
    namespace {
        enum class Kind { Off, Player, Custom };
        constexpr uint64_t kIdTag      = 0x50494C4250564D41ull; // "AMVPBLIP": our blips' ids (+0x90), with the player id
        constexpr size_t kPlayerSize   = 0xB8;
        constexpr size_t kCustomSize   = 0x98;
        constexpr size_t kIdBlockSize  = 0x108;
        constexpr uint32_t kMaxKept    = 128;

        struct Blip {
            SDK::C_ObjectHandle *handle = nullptr;
            uintptr_t reference         = 0;
        };

        // What the next module removes if this one is reloaded (Keep::Slot::MapBlips).
        struct Kept {
            uintptr_t manager;
            uint32_t count;
            SDK::C_ObjectHandle *handles[kMaxKept];
        };

        std::mutex gMutex;
        Kind gKind     = Kind::Off;
        int gIcon      = 0;
        int gColor     = 0;
        uintptr_t gManager = 0;
        std::map<uint64_t, Blip> gBlips;
        bool gCleanedKept = false;

        Kept *KeptBlock() {
            auto *kept = reinterpret_cast<Kept *>(Keep::Get(Keep::Slot::MapBlips));
            if (!kept) {
                kept = static_cast<Kept *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Kept)));
                Keep::Set(Keep::Slot::MapBlips, reinterpret_cast<uint64_t>(kept));
            }
            return kept;
        }

        // gMutex held.
        void SaveKept() {
            if (Kept *kept = KeptBlock()) {
                kept->manager = gManager;
                kept->count   = 0;
                for (const auto &[playerId, blip] : gBlips) {
                    if (kept->count < kMaxKept) {
                        kept->handles[kept->count++] = blip.handle;
                    }
                }
            }
        }

        SDK::C_MapReferenceManager *CurrentManager() {
            LocalPlayerState local;
            if (!ReadLocalPlayer(local) || !local.entity) {
                return nullptr;
            }
            SDK::C_MapReferenceManager *manager = nullptr;
            bool ready                          = false;
            SDK::Try([&] {
                const uintptr_t world = SDK::C_Agent::From(local.entity)->GetWorld();
                manager               = world ? SDK::At<SDK::C_World>(world)->GetMapReferences() : nullptr;
                ready                 = manager && manager->IsReady();
            });
            return ready ? manager : nullptr;
        }

        void RemoveHandle(uintptr_t manager, SDK::C_ObjectHandle *handle) {
            const auto &a = SDK::Addresses();
            if (!handle) {
                return;
            }
            SDK::Try([&] {
                SDK::C_ObjectHandle *h = handle;
                if (h->GetObject()) {
                    SDK::Call<void(uintptr_t, SDK::C_ObjectHandle **)>(a.MapRefManager_Remove, manager, &h);
                }
                SDK::Call<void(SDK::C_ObjectHandle *)>(a.Handle_Release, handle);
            });
        }

        // gMutex held.
        void RemoveAll() {
            for (const auto &[playerId, blip] : gBlips) {
                RemoveHandle(gManager, blip.handle);
            }
            gBlips.clear();
            SaveKept();
        }

        // gMutex held.
        Blip Create(uintptr_t manager, uint64_t playerId, const SDK::Vec3 &at) {
            const auto &a = SDK::Addresses();
            Blip blip;
            const size_t size = gKind == Kind::Player ? kPlayerSize : kCustomSize;
            uintptr_t ref     = 0;
            SDK::Try([&] { ref = SDK::Call<uintptr_t(size_t)>(a.Game_New, size); });
            if (!ref) {
                return blip;
            }
            const float position[3] {at.x, at.y, at.z};
            bool built = false;
            if (gKind == Kind::Player) {
                // A unique id (+0x90): a replica's own lookup never adopts it, nor another player's (zero ids all match).
                alignas(16) uint8_t block[kIdBlockSize] {};
                std::memcpy(block, &kIdTag, 8);
                std::memcpy(block + 8, &playerId, 8);
                built = SDK::Try([&] { SDK::Call<void(uintptr_t, const uint8_t *)>(a.AttachedMapRef_CtorFromIds, ref, block); });
                if (built) {
                    SDK::Try([&] { SDK::Call<void(uintptr_t, const float *, bool)>(a.MapRef_SetPosition, ref, position, false); });
                }
            }
            else {
                built = SDK::Try([&] { SDK::Call<void(uintptr_t, const float *, int, int, bool)>(a.CustomMarkerMapRef_Ctor, ref, position, gIcon, gColor, false); });
            }
            if (!built) {
                Core::Trace("blips: player %llu: the reference could not be built (left allocated)", static_cast<unsigned long long>(playerId));
                return blip;
            }
            SDK::C_ObjectHandle *handle = nullptr;
            SDK::Try([&] { SDK::Call<void(uintptr_t, SDK::C_ObjectHandle **, uintptr_t)>(a.MapRefManager_Register, manager, &handle, ref); });
            blip.handle    = handle;
            blip.reference = handle ? ref : 0;
            Core::Trace("blips: player %llu: %s %p registered, handle %p", static_cast<unsigned long long>(playerId), gKind == Kind::Player ? "Player" : "custom marker", reinterpret_cast<void *>(ref),
                static_cast<void *>(handle));
            return blip;
        }

        bool Alive(const Blip &blip) {
            uintptr_t object = 0;
            return blip.handle && SDK::Try([&] { object = blip.handle->GetObject(); }) && object == blip.reference;
        }
    } // namespace

    std::string SetMapBlips(const std::string &kind, int icon, int color) {
        std::lock_guard lock(gMutex);
        const auto &a = SDK::Addresses();
        if (!a.MapRefManager_Register || !a.MapRefManager_Remove || !a.MapRef_SetPosition || !a.Game_New || !a.Handle_Release || !a.AttachedMapRef_CtorFromIds || !a.CustomMarkerMapRef_Ctor) {
            return "an address of the map blips did not check (sdk.addresses)";
        }
        const Kind wanted = kind == "player" ? Kind::Player : kind == "custom" ? Kind::Custom : Kind::Off;
        if (wanted != gKind || icon != gIcon || color != gColor) {
            RemoveAll();
        }
        gKind  = wanted;
        gIcon  = icon;
        gColor = color;
        return wanted == Kind::Off ? "blips off" : wanted == Kind::Player ? "blips on: the game's Player blip" : "blips on: custom markers, icon " + std::to_string(icon) + ", color " + std::to_string(color);
    }

    std::string MapBlipsInfo() {
        std::lock_guard lock(gMutex);
        std::string text = gKind == Kind::Off ? "off" : gKind == Kind::Player ? "Player blips" : "custom markers";
        text += ", " + std::to_string(gBlips.size()) + " shown";
        for (const auto &[playerId, blip] : gBlips) {
            SDK::Vec3 at {};
            uintptr_t attached = 0;
            SDK::Try([&] {
                const auto *reference = SDK::At<SDK::C_MapReference>(blip.reference);
                at                    = reference->GetPosition();
                if (gKind == Kind::Player) {
                    const SDK::C_ObjectHandle *h = reference->GetAttachedAgent();
                    attached                     = h ? h->GetObject() : 0;
                }
            });
            char line[200];
            std::snprintf(line, sizeof(line), "\n  player %llu: ref %p %s at %.1f %.1f %.1f, attached agent %p", static_cast<unsigned long long>(playerId), reinterpret_cast<void *>(blip.reference),
                Alive(blip) ? "alive" : "GONE", at.x, at.y, at.z, reinterpret_cast<void *>(attached));
            text += line;
        }
        return text;
    }

    void MapBlipsFrame() {
        std::lock_guard lock(gMutex);
        SDK::C_MapReferenceManager *manager = nullptr;
        if (!gCleanedKept) {
            // Blips a reloaded module left: removed if their world is still this one.
            Kept *kept = reinterpret_cast<Kept *>(Keep::Get(Keep::Slot::MapBlips));
            if (!kept || !kept->count) {
                gCleanedKept = true;
            }
            else if ((manager = CurrentManager()) != nullptr) {
                if (kept->manager == SDK::AddressOf(manager)) {
                    for (uint32_t i = 0; i < kept->count && i < kMaxKept; ++i) {
                        RemoveHandle(kept->manager, kept->handles[i]);
                    }
                    Core::Trace("blips: %u left by the previous module removed", kept->count);
                }
                kept->count  = 0;
                gCleanedKept = true;
            }
        }
        if (gKind == Kind::Off) {
            return;
        }
        manager = manager ? manager : CurrentManager();
        if (!manager) {
            return;
        }
        if (SDK::AddressOf(manager) != gManager) {
            // Another world: the old one's references went with it.
            gBlips.clear();
            gManager = SDK::AddressOf(manager);
        }
        std::map<uint64_t, SDK::Vec3> shown;
        for (const NativeCharacter &character : LastNativeCharacters()) {
            uint64_t age            = 0;
            const uintptr_t replica = ReplicaOfPlayer(character.playerId, &age);
            SDK::Vec3 at {};
            if (replica && age < 1000 && SDK::Try([&] { at = SDK::C_Agent::From(replica)->GetPosition(); })) {
                shown[character.playerId] = at;
            }
        }
        bool changed = false;
        for (auto it = gBlips.begin(); it != gBlips.end();) {
            if (!shown.count(it->first) || !Alive(it->second)) {
                RemoveHandle(gManager, it->second.handle);
                it      = gBlips.erase(it);
                changed = true;
            }
            else {
                ++it;
            }
        }
        const auto &a = SDK::Addresses();
        for (const auto &[playerId, at] : shown) {
            auto it = gBlips.find(playerId);
            if (it == gBlips.end()) {
                if (gBlips.size() >= kMaxKept) {
                    continue;
                }
                const Blip blip = Create(gManager, playerId, at);
                if (!blip.handle) {
                    continue;
                }
                it      = gBlips.emplace(playerId, blip).first;
                changed = true;
            }
            const float position[3] {at.x, at.y, at.z};
            SDK::Try([&] { SDK::Call<void(uintptr_t, const float *, bool)>(a.MapRef_SetPosition, it->second.reference, position, true); });
        }
        if (changed) {
            SaveKept();
        }
    }
} // namespace AvatarMP::Game
