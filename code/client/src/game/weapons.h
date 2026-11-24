#pragma once

#include "shared/features/player/player_data.h"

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
    // Any thread: a remote player's character changed clothes; its weapon is given again shortly.
    void RefreshWeapon(uint64_t playerId);

    // Shots (docs/re/weapons.md section 4). Hooks the game server's shots and projectile handlers:
    // the local player's gun shots are queued for sending (bow/throw launches are traced only).
    bool InitShots(uintptr_t localAgentHint);
    // The local player's server agent, so its shots are told from the characters'.
    void SetShooter(uintptr_t agent);
    // Shot entries fired since the last call (0x120 bytes each), empty if none.
    std::string TakeLocalShots();
    // Another player's shots, played by their character on the next update.
    void QueueRemoteShots(uint64_t playerId, const std::string &entries);
    // Client (animation) thread: plays a remote player's queued shots on its replica.
    void PlayShots(uintptr_t replica, uint64_t playerId);

    // Arrows (docs/re/arrows.md, recipe V): every client draws the arrows it is told of. Ours are
    // read from that handler, sent, and others' replayed there with their character as shooter.
    // Client (animation) thread: our own character, and which replica shows which player.
    void SetLocalCharacter(uintptr_t agent);
    void SetReplicaOf(uint64_t playerId, uintptr_t replica);
    // The player's replica is going (re-dressed out of sight): nothing more played on it.
    void ForgetReplicaOf(uint64_t playerId);
    // The player's character is going for good (native leave): its weapon block, shots and arrows
    // are dropped.
    void ForgetWeaponsOf(uint64_t playerId);
    std::string TakeLocalArrows();
    void QueueRemoteArrows(uint64_t playerId, const std::string &records);
    // Main thread, once a frame: plays the queued arrows.
    void PlayArrows();
    // Whether our player fired in the last withinMs (any weapon, a launch seen by the game).
    bool LocalPlayerFiredLately(uint64_t withinMs);
} // namespace AvatarMP::Game
