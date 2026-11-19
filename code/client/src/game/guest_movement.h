#pragma once

#include <cstdint>
#include <string>

namespace AvatarMP::Game {
    // Remote players moved as co-op guests (docs/design/remote_players.md): the sender's own
    // movement block, as its game fills it every frame, is handed on our server to the game's own
    // receiver for that block (docs/re/guest_requests_mounts.md 1.3, 5.3). The game then moves the
    // character, and replicates it to our client, by itself.

    // Client thread, after our own character's animation update: its on-foot block read.
    void CaptureLocalMovement(uintptr_t localAgent, bool mounted);
    // The last block read, packed for the network, when there is a new one (else empty).
    std::string TakeLocalMovement();
    // From the network: a remote player's latest block.
    void ApplyRemoteMovement(uint64_t playerId, const std::string &data);
    void ForgetRemoteMovement(uint64_t playerId);

    // Server thread: hands the player's latest block to the game's receiver for their character.
    // False when there is none fresh, or it is too far from the character (a teleport is due).
    // position: where the block puts the character (the caller places the entity there).
    bool DriveOnFoot(uintptr_t agent, uint64_t playerId, float *position);
    // Their character was moved the native way lately (its replica is then left to the game).
    bool IsNativelyMoved(uint64_t playerId);
} // namespace AvatarMP::Game
