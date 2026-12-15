#pragma once

#include "shared/sync/movement_snapshot.h"

#include <mafianet/get_time.h>
#include <utils/snapshot_buffer.h>

#include <cstdint>
#include <mutex>

namespace AvatarMP::Features::Player {
    // One remote player's movement stream (docs/design/sync.md): every movement sample the player's
    // owner took, stamped with the owner's time on our network clock, in a Framework SnapshotBuffer;
    // sampled once a server tick at the buffer's presentation time (a fixed delay behind), for on foot,
    // riding and flying alike. Owned by the Player replica (Player::Movement) and shared with the
    // PlayerService, which samples it on the game's server thread, so it outlives whichever lets go
    // last.
    //
    // Threads: Push and Reset on the main thread (replication), Sample on the server thread; under
    // _mutex.
    class RemoteMovement final {
      public:
        using Buffer = Framework::Utils::SnapshotBuffer<Shared::Sync::MovementSnapshot, Shared::Sync::MovementSnapshotPolicy>;

        struct Feed {
            Shared::Sync::MovementSnapshot sample;
            bool held     = false; // past the newest sample (or before the oldest): nothing new to show
            bool reset    = false; // a warp since the last Sample: the receiver snaps once
            uint8_t latestKind  = 0;
            uint64_t latestAgeMs = 0;
        };

        static const Framework::Utils::SnapshotBufferConfig &Config();

        // A new sample, taken at `takenAt` (our network clock). Samples not after the newest are dropped
        // (the stream is ordered by the owner's time).
        void Push(const Shared::Sync::MovementSnapshot &sample, MafiaNet::Time takenAt);
        // The sample to show at `now` (our network clock); false while there is none.
        bool Sample(MafiaNet::Time now, Feed &out);
        void Reset();

        // Counters for the trace (main thread reads, approximate).
        uint32_t Warps() const {
            return _warps;
        }

      private:
        std::mutex _mutex;
        Buffer _buffer {&Config()};
        bool _haveLast = false;
        Shared::Sync::MovementSnapshot _last;
        MafiaNet::Time _lastAt      = 0;
        MafiaNet::Time _lastArrival = 0;
        bool _resetPending          = false;
        uint32_t _warps             = 0;
    };
} // namespace AvatarMP::Features::Player
