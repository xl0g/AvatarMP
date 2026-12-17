#pragma once

#include "sdk/types.h"
#include "shared/features/player/player_data.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// The game's own emotes (docs/re/emotes.md): its database, and the local player's emote component.
namespace AvatarMP::Game {
    struct EmoteInfo {
        SDK::Guid guid {};
        uint32_t category      = 0;
        uint32_t animationType = 0; // the index the animation graph plays (EmoteAnimType)
        bool camera            = false;
        uint32_t kinds[3] {};
        std::string name, image;
    };

    // The emote database, in its own order (empty before the world's data is loaded).
    std::vector<EmoteInfo> ListEmotes();
    // The emote `wanted` names in `list`: its number, or its name or image file name with case, spaces
    // and punctuation ignored. -1: none.
    int FindEmote(const std::vector<EmoteInfo> &list, const std::string &wanted);

    struct EmoteState {
        bool found   = false; // the agent has an emote component
        bool local   = false; // the local class (else the remote one)
        bool playing = false;
        bool looping = false;
        SDK::Guid current {};
        uint32_t owned = 0;
    };
    EmoteState ReadEmoteState(uintptr_t agent);

    // Client main thread: the local player plays an emote, or stops, through the emote wheel's own
    // calls (queue, loop, camera and the cancel on movement are the game's). False when it could not.
    bool PlayLocalEmote(uintptr_t localAgent, const SDK::Guid &guid, bool loop);
    bool StopLocalEmote(uintptr_t localAgent);

    // --- Replication (PlayerEntity::emote) ---
    // Main thread, every frame: what the local player plays, as the others are told (a new start
    // counts up `start`).
    Shared::Entities::PlayerEmote GetLocalEmote();
    // Main thread, every frame: the other players' emotes as replicated, played on the characters this
    // game shows for them through the game's own EmoteBase::Play, stopped when theirs stops; a looping
    // one is played again when it ends here first.
    void SetNativeEmotes(std::vector<std::pair<uint64_t, Shared::Entities::PlayerEmote>> emotes);
} // namespace AvatarMP::Game
