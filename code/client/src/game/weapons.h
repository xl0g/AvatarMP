#pragma once

#include "shared/entities/player_entity.h"

#include <cstdint>

namespace AvatarMP::Game {
    // Weapons of remote players (docs/re/weapons.md, recipe A): no item in any inventory. The
    // sender reads its own weapon state on the game's server thread; on the receiver the remote
    // replica's weapon component is handed a weapon description, as the game's replication does.
    using Weapon = Shared::Entities::PlayerWeapon;

    // Server thread: the weapon state of the local player's server agent.
    bool ReadWeapon(uintptr_t agent, Weapon &weapon);

    // Client (animation) thread: gives a remote replica this weapon, when it changed or the
    // replica lost it. playerId keeps its item ids apart from everyone else's.
    void ShowWeapon(uintptr_t replica, uint64_t playerId, const Weapon &weapon);
} // namespace AvatarMP::Game
