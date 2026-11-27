#pragma once

#include <cstdint>
#include <string>

namespace AvatarMP::Game {
    // Remote players moved as co-op guests (docs/design/remote_players.md): the sender's own
    // movement block, as its game fills it every frame, is handed on our server to the game's own
    // receiver for that block (docs/re/guest_requests_mounts.md 1.3-1.5, 5;
    // docs/re/clone_context_tick.md 4). The game then moves the character, and replicates it to our
    // client, by itself.

    // The block kinds, as the movement context types that write them (docs/re/riding.md 1).
    enum class MovementKind : uint8_t {
        None   = 0,
        OnFoot = 2,
        Flying = 7, // ikran
        Riding = 8, // direhorse
    };
    const char *MovementKindName(MovementKind kind);

    // Client thread, after our own character's animation update: the block of its active movement
    // context read (on foot, riding or flying; value fields only, no moving-platform ids).
    void CaptureLocalMovement(uintptr_t localAgent);
    // The last block read, packed for the network (AnimationState part 2), when there is a new one
    // (else empty).
    std::string TakeLocalMovement();
    // From the network: a remote player's latest block.
    void ApplyRemoteMovement(uint64_t playerId, const std::string &data);
    void ForgetRemoteMovement(uint64_t playerId);
    // The kind of a remote player's latest block and its age (false: none yet).
    bool LatestRemoteMovement(uint64_t playerId, MovementKind *kind, uint64_t *ageMs);

    // Hooks the game's per-record collect, where DriveOnFoot's forwarded copies go in.
    bool InitOnFootForward();
    // The position in an agent's on-foot block (server agent or client replica; false: no block).
    // For the replica.walk check: the replica's must follow the character's.
    bool ReadOnFootBlockPosition(uintptr_t agent, float *position);
    // Server thread: hands the player's latest on-foot block to the game's receiver for their
    // character, and a copy to the observers (ForwardOnFoot). False when there is none fresh, or it
    // is too far from the character (a teleport is due). shown: the player's shown (replicated)
    // position, to rebase the blocks of a replay moved elsewhere (may be null). position: where the
    // block puts the character.
    bool DriveOnFoot(uintptr_t agent, uint64_t playerId, const float *shown, float *position);

    // Server thread: the player's latest riding (Riding) or flying (Flying) block into the
    // character's own block, its receiver, then the movement context's update. Only while the
    // character is mounted on the matching mount.
    enum class DriveResult : uint8_t {
        Driven,
        Stale,    // no fresh block of that kind (the player is between kinds, or silent)
        Rebasing, // the blocks are far from the shown pose: a new offset is being measured
        Failed,   // unreadable character, or the receiver crashed (caught)
        Held,     // no new block since the last one handed over: only the movement context ran
    };
    struct MountedDrive {
        float riderBlock[3] {}; // where the block (rebased) puts the rider and the mount
        float mountBlock[3] {};
        int teleportState = -1;
    };
    DriveResult DriveMounted(uintptr_t agent, uint64_t playerId, MovementKind kind, const float *shown, MountedDrive *drive);

    // Replication check (any thread, reads only): the character's server block of that kind against
    // the same block on its client replica, field by field, plus the container's dirty and listener
    // state. One line for the trace.
    // Server thread: after a Teleport of one of our characters (they have no game client to answer
    // it), the teleport acknowledged as a client's "teleport done" would, then the movement context's
    // update that applies it. Returns the teleport state seen (-1: none).
    int SettleTeleport(uintptr_t agent);
    // Server thread, every tick: the server's time in ms, our own agent's container clock
    // (ReadContainerClock). The time a block is handed to the game's receiver with (header
    // +0x20/+0x28) when the character's own container has no clock.
    void SetServerClock(int64_t ms);
    // Server thread: the clock of an agent's replicated state container, as the server stamps what
    // it sends (docs/re/native/replication.md 6.1: (*(C+0x50))(*(C+0x58), *(C+0x10))). Not C+0x320:
    // that is the time of the last block received and stands still. False without one.
    bool ReadContainerClock(uintptr_t agent, int64_t *ms);
    // Read only: the agent's teleport controller state (tp+0xC8), -1 without one.
    int TeleportState(uintptr_t agent);

    // An agent's state block of a type (descRva: the RVA of the type's descriptor global, u16 id at
    // +0xD4), from its replicated state container *(agent+0x7A8); 0 if none. Server agents and client
    // replicas alike.
    uintptr_t StateBlockOf(uintptr_t agent, uintptr_t descRva);

    std::string DescribeReplication(uintptr_t serverAgent, uintptr_t replica, MovementKind kind);

    // Their character was moved the native way lately (its replica is then left to the game).
    bool IsNativelyMoved(uint64_t playerId);
    // Extra state blocks the owner's game writes for its own agent (14 look/aim point, 82 movement
    // input; docs/re/native/state_blocks.md). Capture on the animation thread (our agent), take for
    // AnimationState part 3; apply on receipt; drive on the server thread, once per new message.
    void CaptureLocalExtraBlocks(uintptr_t localAgent);
    std::string TakeLocalExtraBlocks();
    void ApplyRemoteExtraBlocks(uint64_t playerId, const std::string &data);
    bool DriveExtraBlocks(uintptr_t agent, uint64_t playerId);
    void ForgetRemoteExtraBlocks(uint64_t playerId);
} // namespace AvatarMP::Game
