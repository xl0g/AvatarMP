#pragma once

#include "shared/features/player/player_entity.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace AvatarMP::Features::Player {
    // The mount adapter (docs/design/remote_players_v2.md, step 4): a remote player who rides is shown
    // the way the game's host shows a co-op guest who rides (docs/re/guest_requests_mounts.md 5.2,
    // clone_context_tick.md 4). Their character gets an owned mount of the same kind (an NPC from a
    // mount config, AssignOwnedMount into its slot), then the guest's mount-up request; every tick
    // the player's own riding (or flying) block goes into the character's block, its receiver and the
    // movement context's update, so our server moves rider and mount and replicates them; each
    // observer's game seats the rider in its remote riding context. Getting off: the guest's dismount
    // request, then the slot released and the mount despawned. No placement by hand anywhere.
    //
    // Owned by the PlayerService; game's server thread only. The heavy steps run as the service's
    // jobs (MountUp, Dismount); Update is the light per-tick drive. Every step reads its result back
    // and traces it ("ride: ...").
    class MountAdapter final {
      public:
        using Mount = Shared::Entities::PlayerMount;

        enum class Need : uint8_t { Nothing, MountUp, Dismount };
        // What the character needs for its player's mount state (the service queues the job).
        Need Plan(uint64_t playerId, uintptr_t agent, const Mount &wanted);

        // Jobs: true when done (removed), false to keep it for a later tick; used: native work done.
        bool RunMountUp(uint64_t playerId, uintptr_t agent, const Mount &wanted, uint64_t now, bool &used);
        bool RunDismount(uint64_t playerId, uintptr_t agent, uint64_t now, bool &used);

        // Every tick: the riding block of each seated character, and the checks.
        void Update(uint64_t now);
        // The character's movement is the adapter's now (not the on-foot drive's).
        bool DrivesMovement(uint64_t playerId) const;

        // The character goes (before its native leave): off its mount, the slot released, the mount
        // despawned. native false: the game session is gone, only our records go. A short report.
        std::string Release(uint64_t playerId, uintptr_t agent, bool native);
        // Everything forgotten without native calls (the native context changed).
        void Reset();

      private:
        enum class State : uint8_t {
            Spawned,     // the mount NPC exists, waiting for its GUID
            Mounting,    // owned and the mount-up asked: waiting for the game to seat the character
            Riding,      // seated: driven every tick
            Dismounting, // the dismount asked: the mount released a moment later
        };
        static const char *StateName(State state);

        struct Rider {
            State state      = State::Spawned;
            int type         = 1; // 0 ikran, 1 direhorse
            uintptr_t agent  = 0; // the character
            uintptr_t mount  = 0; // its mount NPC (server agent)
            uintptr_t record = 0; // the mount's spawn record, as spawned
            uint64_t group[2] {};  // its spawn group, to despawn it by id
            uint64_t guid[2] {};
            uint64_t since   = 0; // state entered
            bool drives      = false;
            // Riding checks, over the last trace period.
            uint64_t checkAt = 0;
            uint32_t driven = 0, held = 0, stale = 0, rebasing = 0, failed = 0;
            int teleportState = -1;
            float riderBlock[3] {};
            float mountBlock[3] {};
        };
        std::unordered_map<uint64_t, Rider> _riders;
        // Players whose mount-up failed: not tried again until they get off (their state says so).
        std::unordered_set<uint64_t> _failed;

        static bool Wants(const Mount &wanted);
        void Fail(uint64_t playerId, const char *why);
        void CheckSeated(uint64_t playerId, Rider &rider, uint64_t now);
        void Drive(uint64_t playerId, Rider &rider, uint64_t now);
    };
} // namespace AvatarMP::Features::Player
