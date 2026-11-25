#pragma once

#include "game/teleport.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace AvatarMP::Features::Player {
    // Keeps every remote player's character in sync on our game server, and says so
    // (docs/design/character_sync.md). One verdict per character per server tick, from what the
    // game shows: where the character stands against its player's pose, and its teleport
    // controller. When it drifts out, the repairs come in a fixed order, each given time to work
    // before the next, and each traced, crumbed and counted in checks.log:
    //
    //   Busy (controller in 2..6) > kBusyMs ──▶ unblock it: state 2 ForceFinishTeleport, 5/6 the
    //                                           client's answers (SettleTeleport); then wait
    //   Far (> kFarM from the pose) > kFarMs ───▶ RequestTeleport to the pose (native, instant);
    //                                           then wait kRepairMs
    //   still busy or far after its repair ────▶ Replace (rate-limited, last resort)
    //   in reach and idle ─────────────────────▶ Synced (the episode's repairs reset)
    //
    // Replacing a character is the expensive repair (a new agent; parked ones have crashed the
    // pool before, respawn.md 4): at most one per player per kReplaceEveryMs, else it stays
    // Stuck and fails its check until the player moves back within reach.
    //
    // Threads: the game's server thread only (PlayerService::Update).
    class CharacterSync final {
      public:
        // DriveOnFoot hands no movement block past this gap (guest_movement.cpp).
        static constexpr float kFarM               = 20.0f;
        static constexpr uint64_t kFarMs           = 750;
        static constexpr uint64_t kBusyMs          = 2000;
        static constexpr uint64_t kRepairMs        = 1500;
        static constexpr uint64_t kReplaceEveryMs  = 15000;
        static constexpr uint64_t kSettleAfterMade = 3000;

        enum class State : uint8_t { Synced, Far, Busy, Repairing, Stuck };
        static const char *StateName(State state);

        struct Observation {
            uint64_t playerId = 0;
            uint64_t index    = 0; // the character (traces)
            uintptr_t agent   = 0;
            uint64_t madeAt   = 0;
            bool exempt       = false; // dead here or riding: other code places it
            bool hasPose      = false;
            float pose[3] {};
            float heading     = 0.0f;
            bool hasPosition  = false;
            float position[3] {};
            Game::TeleportInfo teleport;
        };

        enum class Action : uint8_t { None, Replace };

        // One character, one tick. Replace: the caller despawns it (a new one follows).
        Action Observe(const Observation &seen, uint64_t now);
        // The player's character went away (despawned, left).
        void Forget(uint64_t playerId);
        // Forgets every player not in the list (those who left).
        void KeepOnly(const std::vector<uint64_t> &playerIds);

      private:
        struct Track {
            State state        = State::Synced;
            uint64_t since     = 0; // in this state since
            uint64_t farSince  = 0; // 0: within reach
            uint64_t busySince = 0; // 0: controller idle
            // Repairs tried in this episode (since it was last in sync), and when the last one was.
            bool settled       = false; // the controller unblocked by hand
            bool teleported    = false; // a native teleport to the pose
            uint64_t repairAt  = 0;
            uint64_t replacedAt = 0;
        };
        std::unordered_map<uint64_t, Track> _tracks;

        void Enter(Track &track, State state, uint64_t now, const Observation &seen, const char *why);
    };
} // namespace AvatarMP::Features::Player
