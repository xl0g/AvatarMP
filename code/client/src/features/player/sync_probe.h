#pragma once

#include "shared/sync/sync_metrics.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace AvatarMP::Features::Player {
    // Observer-side sync measurement (docs/design/sync.md, P0): per remote player, the pose stream
    // this client receives (owner time) against the replica it draws, every frame. Works the same for
    // a real player, a replay and the server's bot (`/bot follow`: the player 3 s late as another
    // player), so one game measures itself.
    //
    // Output: a `sync:` trace line per player once a second (last 5 s), `sync stats [seconds]` in the
    // live console (Report), and the checks sync.snaps / sync.stalls.
    //
    // Threads: main thread (Player replica hooks, PostUpdate, the console's poll), under _mutex.
    class SyncProbe final {
      public:
        // The receiver's presentation delay: the target the drawn body is measured against is the
        // owner stream this far back (Player's pose buffer and the movement feed use it).
        static constexpr double kPresentationDelayMs = 100.0;
        static constexpr double kTraceWindowMs       = 5000.0;

        // A pose of the stream, at the owner's time on our network clock (ms).
        void OnOwnerPose(uint64_t playerId, const std::string &nickname, double ownerTimeMs, const glm::vec3 &position);
        void Forget(uint64_t playerId);
        void Reset();

        // Every frame: reads each measured player's drawn replica, traces once a second.
        void Frame();

        // Every player's stats over the last `seconds` (1..60), one line each.
        std::string Report(int seconds);

        // Receiver clock, fractional ms (MafiaNet time).
        static double NowMs();

      private:
        struct Track {
            std::string nickname;
            Shared::Sync::SyncMetrics metrics;
        };
        static std::string Line(uint64_t playerId, const Track &track, const Shared::Sync::SyncStats &stats);

        std::mutex _mutex;
        std::unordered_map<uint64_t, Track> _tracks;
        double _lastTraceMs = 0.0;
    };
} // namespace AvatarMP::Features::Player
