#pragma once

#include "server_world.h"

#include "shared/entities/player_entity.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace AvatarMP::Game {
    // Remote players shown with the game's own player character (docs/re/remote_player.md): for
    // each one, a player agent made on the game's in-process server from a client object of our
    // own. Its replica on this client is placed on the player's pose and animated with the
    // player's animation variables.

    // Client side: hooks the per-agent animation update (placing and animating the replicas, and
    // reading the local player's variables).
    bool InitNativePlayers();

    // On the game's server thread, from the WorldOwner::Tick hook: makes, moves and parks the
    // player agents.
    void ProcessNativePlayers(uintptr_t worldOwner);

    // The remote players to show, every frame. Characters are kept and reused: a player who leaves
    // has theirs parked out of sight for the next one.
    void SetNativePlayers(const RemotePlayerPose *poses, size_t count);

    // The local player's animation variables, encoded for AnimationState: those changed since the
    // last call, or all of them. Empty when there is nothing to send.
    std::string CaptureLocalAnimation(bool all);

    // Looks (shared/entities/player_entity.h): the local player's, read on the game's server
    // thread every few seconds (false until known), and the remote players' to give their
    // characters.
    bool GetLocalLook(Shared::Entities::PlayerLook &look);
    // Hair, tattoos and other features are equipped in the characters' own inventories, which
    // might reach the real save (docs/re/remote_appearance.md section 10): off until tested.
    void SetNativeFeatures(bool enabled);
    void SetNativeLooks(std::vector<std::pair<uint64_t, Shared::Entities::PlayerLook>> looks);

    // A remote player's animation variables, applied to their character a little later, in step
    // with their pose (which is shown delayed too).
    void ApplyRemoteAnimation(uint64_t playerId, const std::string &data);
} // namespace AvatarMP::Game
