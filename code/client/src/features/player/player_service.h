#pragma once

#include "character_sync.h"
#include "player_mount.h"
#include "remote_movement.h"

#include "shared/features/player/player_entity.h"

#include <glm/vec3.hpp>

#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace AvatarMP::Features::Player {
    // Owns the remote players' native characters (docs/design/remote_players_v2.md, step 1). Which
    // players have one comes from replication only: a Player replica streamed in asks for a
    // character, streamed out (or gone) asks for its removal. Every native operation is a job in
    // one queue, run on the game's server thread (Update, from the WorldOwner::Tick hook) under a
    // per-tick budget. Owned by the Application (no singleton).
    //
    // Threads: Notify* and Reset are called on the main thread (replication, connection), Update on
    // the game's server thread. They meet only in the inbox, under _inboxMutex; everything else is
    // the server thread's.
    class PlayerService final {
      public:
        // At most this many heavy jobs (spawn, despawn, free, look change, mount steps) per server tick (about
        // 30 a second): two characters rebuilt in one tick crashed the game (2026-11-20).
        static constexpr int kHeavyJobsPerTick = 1;
        // A character's player's look is waited for this long before it is made undressed.
        static constexpr uint64_t kLookWaitMs = 3000;
        // A new character is tried at most this often while our own client is not in game yet.
        static constexpr uint64_t kSpawnRetryMs = 1000;
        // Native leave: the client lives on after enter 13 at least this long (13 -> 17 natively)
        // and until its GUID left the RogueServer's map; past the cap it is kept for good (R2).
        static constexpr uint64_t kFreeAfterMs   = 1000;
        static constexpr uint64_t kFreeCapMs     = 10000;
        // The game itself waits while the agent has pending profile operations; we wait this long.
        static constexpr uint64_t kLeaveWaitCapMs = 10000;

        // Registers the client Player type for the player entity and the server-tick entry point.
        // Once, before connecting.
        static void Install();

        // Game's server thread, every tick.
        void Update(uintptr_t worldOwner);
        // Session ended (main thread): every character leaves through the same despawn path.
        void Reset();

        // Main thread, from the Player replica's Replica3 hooks.
        void NotifyStreamedIn(uint64_t playerId, const std::string &nickname, bool isLocal, const Shared::Entities::PlayerLook &look, float health, const Shared::Entities::PlayerMount &mount,
            const glm::vec3 &position, std::shared_ptr<RemoteMovement> movement = nullptr);
        void NotifyState(uint64_t playerId, const Shared::Entities::PlayerLook &look, float health, const Shared::Entities::PlayerMount &mount);
        void NotifyStreamedOut(uint64_t playerId, bool isLocal);

      private:
        using Look  = Shared::Entities::PlayerLook;
        using Mount = Shared::Entities::PlayerMount;

        // --- Inbox (main thread -> server thread) ---
        enum class EventKind : uint8_t { StreamedIn, State, StreamedOut, Reset };
        struct Event {
            EventKind kind;
            uint64_t playerId = 0;
            std::string nickname;
            Look look;
            float health = -1.0f;
            Mount mount;
            float position[3] {};
            std::shared_ptr<RemoteMovement> movement;
        };
        std::mutex _inboxMutex;
        std::vector<Event> _inbox;

        // --- Server thread from here on ---
        enum class JobKind : uint8_t { Spawn, Despawn, Look, Free, MountUp, Dismount };
        static const char *KindName(JobKind kind);
        struct Job {
            JobKind kind;
            uint64_t playerId = 0; // Free: 0, the leaving client is named by index
            uint64_t index    = 0; // Free: the leaving character
            uint64_t queuedAt = 0;
            bool deferredTraced = false;
        };
        std::deque<Job> _jobs;
        std::vector<Job> _staged; // queued since the last RunJobs: run from the next one on

        // A streamed-in remote player and its character, if made.
        struct Slot {
            std::string nickname;
            bool streamed = false;
            Look look;              // wanted, as replicated
            float health = -1.0f;
            Mount mount;            // wanted: whether it rides, and on what (the mount adapter's)
            float position[3] {};   // as constructed: where the character is made without a pose yet
            std::shared_ptr<RemoteMovement> movement; // its stream, sampled every tick (FeedMovement)
            uint64_t requestedAt = 0;
            // Its character (agent 0: none).
            uint64_t index        = 0;
            uintptr_t agent       = 0;
            uintptr_t client      = 0;
            uintptr_t realClient  = 0;
            uintptr_t ownLogin    = 0;
            bool shared           = true;
            uint64_t madeAt       = 0;
            // Look staging (as before step 1, now per player here): given, and the latest wanted
            // once it has held.
            Look given;
            uint64_t lookAt       = 0;
            Look pending;
            uint64_t pendingSince = 0;
            uint64_t checkAt      = 0; // the worn check after a look change
            // Death here: replaced by a new character once its player lives again.
            uint64_t diedAt = 0;
            bool playerDied = false;
            uint64_t leaveWaitSince = 0;
        };
        std::unordered_map<uint64_t, Slot> _slots;
        // Every character's sync verdict and repairs (server thread).
        CharacterSync _sync;

        // A character that left the world (enter 13 done) and whose client waits to be freed.
        struct Leaving {
            uint64_t playerId  = 0;
            uint64_t index     = 0;
            uintptr_t client   = 0;
            uintptr_t ownLogin = 0;
            bool shared        = true;
            uint64_t closedAt  = 0;
            bool freeQueued    = false;
            int lastFound      = -3; // last T6 result traced
        };
        std::vector<Leaving> _leaving;
        // Clients kept for good (R2): still drained, never freed.
        std::vector<uintptr_t> _kept;
        // Characters forgotten last tick, forgotten once more: a frame of the client's animation
        // thread that was naming the replica while we forgot it may have put it back.
        struct Forgotten {
            uint64_t playerId;
            uint64_t index;
            uintptr_t agent;
        };
        std::vector<Forgotten> _forgetAgain;
        // Native riding (docs/design/remote_players_v2.md, step 4).
        MountAdapter _mounts;

        uint64_t _nextIndex     = 1;     // monotonic: a character index (its GUID) is never reused
        bool _broken            = false; // a spawn went wrong: no more spawns
        bool _freeUnsafe        = false; // a free crashed: every later leave keeps its client (R2)
        uintptr_t _realClient   = 0;     // our own game client the characters were made under
        uint64_t _lastSpawnTry  = 0;
        uint64_t _checkedAt = 0; // last observer-side check (Checks)
        uint64_t _lastSummaryAt = 0;
        uint64_t _lastPacketsAt = 0;
        size_t _deferredSinceSummary = 0;

        void TakeInbox(uint64_t now);
        void Queue(JobKind kind, uint64_t playerId, uint64_t index, uint64_t now);
        bool HasJob(JobKind kind, uint64_t playerId) const;
        void CancelJobs(uint64_t playerId);
        void DropNativeContext(const char *why);
        void PlanLooksAndDeaths(uint64_t now);
        void PlanMounts(uint64_t now);
        void RunJobs(uintptr_t worldOwner, uint64_t now);
        // Every character's movement sample for this tick, to the game (docs/design/sync.md).
        void FeedMovement(uint64_t now);
        uint64_t _feedTraceAt = 0;
        void WatchLeaving(uintptr_t worldOwner, uint64_t now);

        // Job bodies: true when the job is done (removed), false to keep it for a later tick.
        // used: whether it did native work (counts against the budget).
        bool RunSpawn(uintptr_t worldOwner, const Job &job, uint64_t now, bool &used);
        bool RunDespawn(uintptr_t worldOwner, const Job &job, uint64_t now, bool &used);
        bool RunLook(const Job &job, uint64_t now, bool &used);
        bool RunFree(uintptr_t worldOwner, const Job &job, uint64_t now, bool &used);
        bool RunMount(const Job &job, uint64_t now, bool &used);
    };
} // namespace AvatarMP::Features::Player
