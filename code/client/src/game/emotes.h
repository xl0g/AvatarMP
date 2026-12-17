#pragma once

#include "sdk/types.h"

#include <cstdint>
#include <string>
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
} // namespace AvatarMP::Game
