#pragma once

#include "server_world.h"

#include "shared/features/player/player_entity.h"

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

    // Looks (shared/features/player/player_entity.h, appearance.h). Our character's gender and face as it
    // has them now (false until known), for the editor; the look chosen in the editor, worn by our
    // own character on the next server tick; and the remote players' looks, for their characters.
    bool GetLocalLook(Shared::Entities::PlayerLook &look);
    void SetMyLook(const Shared::Entities::PlayerLook &look);
    // Weapons (weapons.h): ours as the game has it now, and the remote players' for their characters.
    bool GetLocalWeapon(Shared::Entities::PlayerWeapon &weapon);
    // Items (16-byte item type GUIDs, counts) put in our own inventory on the next server tick.
    // Whether our own player is in the world (the game's client in its in-game state).
    bool IsLocalInWorld();
    // From the server: 1 teleport to position/heading, 2 heal, 3 revive (or heal when alive).
    void QueueLocalAction(int kind, const float *position, float heading);
    // The server's spawn point (x, y, z, heading): our player is put there on entering the world.
    void SetServerSpawn(bool has, const float *spawn);
    // The weapons the server gives on entering the world (GameRules), by item name.
    void SetServerLoadout(std::vector<std::string> items);
    void GiveToMe(const std::vector<std::pair<std::string, int>> &items);
    // The remote players' mounts (mounts.h), for their characters.
    // The remote players' health (PvP: their characters show it).
    void SetNativeHealths(std::vector<std::pair<uint64_t, float>> healths);
    void SetNativeMounts(std::vector<std::pair<uint64_t, Shared::Entities::PlayerMount>> mounts);
    void SetNativeWeapons(std::vector<std::pair<uint64_t, Shared::Entities::PlayerWeapon>> weapons);
    void SetNativeLooks(std::vector<std::pair<uint64_t, Shared::Entities::PlayerLook>> looks);

    // A remote player's animation variables, applied to their character a little later, in step
    // with their pose (which is shown delayed too).
    void ApplyRemoteAnimation(uint64_t playerId, const std::string &data);
} // namespace AvatarMP::Game
