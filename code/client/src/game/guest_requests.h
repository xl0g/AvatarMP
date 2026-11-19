#pragma once

#include "shared/entities/player_entity.h"

#include <cstdint>
#include <string>

namespace AvatarMP::Game {
    // Looks of remote players changed the co-op way (docs/design/remote_players.md,
    // docs/re/guest_requests_looks.md): our server grants what a co-op host would, then hands the
    // character's own replicator the request the guest's game would send, to the game's handler.
    // The game applies it and replicates it to our client by itself. Server thread only.

    // Outfit pieces (vanity overrides) of the look: each unlocked on the character if needed, then
    // requested. Returns a short report, or empty when the requests are not usable (use the old way).
    std::string RequestOutfit(uintptr_t agent, const Shared::Entities::PlayerLook &look);
} // namespace AvatarMP::Game
