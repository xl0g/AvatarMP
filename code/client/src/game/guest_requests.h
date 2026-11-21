#pragma once

#include "shared/features/player/player_entity.h"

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
    // The outfit pieces of the previous look that this one no longer has, cleared by key (the game's
    // clear-override request).
    std::string ClearRemovedOutfit(uintptr_t agent, const Shared::Entities::PlayerLook &previous, const Shared::Entities::PlayerLook &look);
    // Gear pieces of the look that the previous one did not have: each made in the character's
    // inventory, then the guest's equip request (the game unequips the old piece and tells observers,
    // with the new piece's full description).
    // Hair, tattoos, warpaint... (customization feature items) of the look the previous one did not
    // have: owned (made if needed), then equipped by the equip request; and the face's changed
    // sliders by the facial requests. The gender is kept.
    std::string RequestFeatures(uintptr_t agent, const Shared::Entities::PlayerLook &previous, const Shared::Entities::PlayerLook &look);
    // The gender, by the game's own request (also its pronoun field and character data refresh).
    std::string RequestGender(uintptr_t agent, bool isMale);
    std::string RequestGear(uintptr_t agent, const Shared::Entities::PlayerLook &previous, const Shared::Entities::PlayerLook &look);
    // A character going for good (native leave): the items made and unlocks granted for it forgotten.
    void ForgetRequests(uintptr_t agent);
} // namespace AvatarMP::Game
