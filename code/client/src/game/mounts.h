#pragma once

#include "shared/features/player/player_entity.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace AvatarMP::Game {
    // Mounts of remote players (docs/re/mounts.md). The sender reads its own mount on the client
    // (state, pose, animation variables); for each remote player who rides, their character gets
    // the same kind of mount on the game's server, linked as its rider, placed and animated here.
    using Mount = Shared::Entities::PlayerMount;

    bool InitMounts();

    // Client (animation) thread, from the per-agent animation hook.
    // The local player's agent, after its update: reads whether it rides, and on what.
    void ReadLocalRider(uintptr_t agent);
    // Any other agent, before its update: the local player's mount is read after (returns true when
    // it was), a remote player's mount is placed and animated before.
    bool IsLocalMount(uintptr_t agent);
    void ReadLocalMount(uintptr_t self, uintptr_t agent);
    bool ShowRemoteMount(uintptr_t self, uintptr_t agent);
    bool AnyRemoteMount();

    // The local player's mount state now, and its animation variables to send (changed ones, or all).
    Mount GetLocalMount();
    std::string CaptureMountAnimation(bool all);
    void ApplyMountAnimation(uint64_t playerId, const std::string &data);

    // Game's server thread: the characters of remote players and their mount states; spawns,
    // links, moves and puts away their mounts.
    struct RiderInfo {
        uint64_t playerId;
        uintptr_t agent;
        Mount mount;
    };
    void ProcessMounts(const std::vector<RiderInfo> &riders);

    // Our own mount, on request from the overlay (type 0 ikran, 1 direhorse): spawned beside our
    // character on the next server tick and mounted at once. Server thread: SummonPending.
    void RequestSummon(int type);
    // Our character gets off its mount (on the next server tick).
    void RequestDismount();
    // Client: which replica shows which remote player (for their riding), and whether that rider
    // is attached to its mount by the game (then it is not placed by hand).
    void SetRiderReplica(uint64_t playerId, uintptr_t replica);
    bool IsRiding(uint64_t playerId);
    // The player is on a mount, as their game last said.
    bool RemoteMounted(uint64_t playerId);
    // Game's server thread: whether that character is seated on its mount by the game (then it is
    // not teleported: its riding context places it).
    bool IsSeatedCharacter(uintptr_t agent);
    // Game's server thread: that player's character is going (native leave, before it): its mount
    // unlinked from it and put away, and its replicas' riding links forgotten. A short report.
    // native false: the game session is gone, only our records are dropped.
    std::string ReleaseMountOf(uint64_t playerId, uintptr_t agent, bool native);
    void SummonPending(uintptr_t localAgent);
} // namespace AvatarMP::Game
