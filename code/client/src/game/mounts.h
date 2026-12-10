#pragma once

#include "shared/features/player/player_data.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace AvatarMP::Game {
    // Mounts of remote players (docs/re/mounts.md). The sender reads its own mount on the client
    // (state, pose, animation variables). The native way (default) is the player feature's mount
    // adapter (features/player/player_mount.h): it tells this module which riders it seated and their
    // mounts, whose replicas are then animated here and left to the game. The fallback
    // (gFallbackPuppetMounts): a puppet of the same kind beside the character, placed by hand.
    using Mount = Shared::Entities::PlayerMount;

    bool InitMounts();

    // Client (animation) thread, from the per-agent animation hook.
    // The local player's agent, after its update: reads whether it rides, and on what.
    void ReadLocalRider(uintptr_t agent);
    // Any other agent, before its update: the local player's mount is read after (returns true when
    // it was), a remote player's mount is placed and animated before.
    bool IsLocalMount(uintptr_t agent);
    // Our own mount's client agent as last seen (0 if none).
    uintptr_t LocalMountAgent();
    void ReadLocalMount(uintptr_t self, uintptr_t agent);
    bool ShowRemoteMount(uintptr_t self, uintptr_t agent);
    bool AnyRemoteMount();

    // The local player's mount state now, and its animation variables to send (changed ones, or all).
    Mount GetLocalMount();
    // The client replica of the player's mount, as last drawn (0 if none seen).
    uintptr_t MountReplicaOf(uint64_t playerId);
    // Main thread, every frame: the native riders' replicas against their mounts (ride.* checks) and
    // our own rider against our own mount (calib: lines).
    void MeasureNativeRiders();
    std::string CaptureMountAnimation(bool all);
    void ApplyMountAnimation(uint64_t playerId, const std::string &data);

    // Game's server thread, fallback only: the characters of remote players and their mount states;
    // spawns, moves and puts away their puppet mounts (never linked to the character).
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
    // is seated on its mount by the game (then its replica is not placed by hand).
    void SetRiderReplica(uint64_t playerId, uintptr_t replica);
    bool IsRiding(uint64_t playerId);
    // The player is on a mount, as their game last said.
    bool RemoteMounted(uint64_t playerId);
    // Native riding (from the mount adapter, game's server thread): the player's character is seated
    // (riding true: its replica is left to the game) or got off; its mount's GUID (its replica is then
    // animated, never placed).
    void SetNativeRider(uint64_t playerId, int type, bool riding);
    void SetNativeMountShown(uint64_t playerId, const uint64_t guid[2], int type, bool shown);
    // Client: each frame a rider's replica is drawn: the observer's checks of a native mount-up and
    // dismount, traced ("ride: replica ...").
    void ObserveRiderReplica(uint64_t playerId, uintptr_t replica);
    // Game's server thread: that player's character is going (native leave, before it): its mount
    // unlinked from it and put away, and its replicas' riding links forgotten. A short report.
    // native false: the game session is gone, only our records are dropped.
    std::string ReleaseMountOf(uint64_t playerId, uintptr_t agent, bool native);
    void SummonPending(uintptr_t localAgent);
} // namespace AvatarMP::Game
