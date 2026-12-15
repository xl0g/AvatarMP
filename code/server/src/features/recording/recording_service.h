#pragma once

#include "features/player/presentation_relay.h"

#include "shared/features/player/player_entity.h"

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace Framework::Integrations::Server {
    class Instance;
}

namespace AvatarMP::Features::Recording {
    // Every real player's session, recorded while they are connected (recordings/<nickname>_<stamp>.rec
    // beside the server), and replayed later by a server-owned avatar that sends observers exactly what
    // that player's game sent: a remote player's data without a second PC.
    //
    // File format (little endian), version 1:
    //   header: char[4] "AMPR", u16 version, u16 sizeof(PlayerLook), u16 sizeof(PlayerWeapon),
    //           u16 sizeof(PlayerMount), i64 start (unix ms), u64 the player's network id then,
    //           u16 nickname length, nickname bytes
    //   records: u8 type, u32 time (ms since the start, steady clock), u32 size, size bytes
    //     1 Pose:     position, velocity (3 f32 each), rotation (4 f32 w x y z), crouched, airType,
    //                 traversal, charged (u8 each), jumps u16, health f32, maxHealth f32 (54 bytes)
    //     2 Look:     PlayerLook as it is in memory
    //     3 Weapon:   PlayerWeapon as it is in memory
    //     4 Mount:    PlayerMount as it is in memory
    //     5 AnimationState: u8 part (as relayed), then the data as relayed
    //     6 Shots:    the entries as relayed
    //     7 Arrows:   the entries as relayed
    //   Pose/Look/Weapon/Mount are written at the tick that sees them changed; 5-7 when they arrive.
    //
    // Threads: the Notify* functions run on the packet thread and only queue; everything else runs
    // on the tick thread. Files are written by a thread of the service's own, loaded and listed on
    // the Framework's background workers.
    class RecordingService final {
      public:
        using Say = std::function<void(const std::string &)>;

        RecordingService(Framework::Integrations::Server::Instance &server, Say say);
        ~RecordingService();

        RecordingService(const RecordingService &)            = delete;
        RecordingService &operator=(const RecordingService &) = delete;

        void Update();
        // Closes every recording and removes every replay.
        void Reset();

        // Packet thread: what was relayed from a player, recorded for them.
        void NotifyAnimationState(uint64_t playerId, uint8_t part, const std::string &data);
        // A player's movement sample (now on the transform tier, docs/design/sync.md), recorded as the
        // AnimationState part 2 (version 4) it used to be, timed by when it was taken (server clock):
        // recordings keep one format and replay through the same path.
        void NotifyMovement(uint64_t playerId, const Shared::Entities::MovementSample &sample, uint64_t takenAtMs);
        void NotifyShots(uint64_t playerId, const std::string &entries);
        void NotifyArrows(uint64_t playerId, const std::string &entries);

        // Any thread: whether this entity is a replay's avatar (it has no game: nothing is sent to it).
        bool IsReplay(uint64_t entityId) const;

        // "rec ..." (chat /rec and the test endpoint), on the tick thread. `senderId` is the player who
        // asked: `here` places a replay beside them.
        void HandleCommand(uint64_t senderId, const std::vector<std::string> &args);

        enum RecordType : uint8_t {
            Pose           = 1,
            Look           = 2,
            Weapon         = 3,
            Mount          = 4,
            AnimationState = 5,
            Shots          = 6,
            Arrows         = 7,
        };

        struct PoseState {
            glm::vec3 position {0.0f};
            glm::vec3 velocity {0.0f};
            glm::quat rotation = glm::identity<glm::quat>();
            uint8_t crouched  = 0;
            uint8_t airType   = 0;
            uint8_t traversal = 0;
            uint8_t charged   = 0;
            uint16_t jumps    = 0;
            float health      = -1.0f;
            float maxHealth   = 0.0f;
            bool operator==(const PoseState &) const = default;
        };

        struct Record {
            double time = 0.0; // seconds since the recording's start
            uint8_t type = 0;
            std::string payload;
        };

        struct LoadedRecording {
            std::string file;
            std::string nickname;
            std::vector<Record> records; // by time
            std::string error;
        };

      private:
        // --- Recording (tick thread) ---
        struct Recorder {
            std::string nickname;
            std::string path;
            double startedAt = 0.0;
            std::string pending;
            uint64_t bytes = 0;
            bool capped    = false; // past kMaxFileBytes: no longer written
            bool havePose = false, haveLook = false, haveWeapon = false, haveMount = false;
            PoseState pose;
            Shared::Entities::PlayerLook look;
            Shared::Entities::PlayerWeapon weapon;
            Shared::Entities::PlayerMount mount;
        };
        void UpdateRecorders(double now);
        void OpenRecorder(uint64_t id, const std::string &nickname, double now);
        void CloseRecorder(Recorder &recorder);
        void Append(Recorder &recorder, double now, uint8_t type, const void *data, size_t size);
        void FlushRecorders();
        std::map<uint64_t, Recorder> _recorders;
        std::set<std::string> _usedPaths;
        double _lastFlush = 0.0;

        // Packet thread -> tick thread.
        struct Event {
            uint64_t playerId;
            double at;
            uint8_t type;
            std::string payload;
        };
        void Queue(uint64_t playerId, uint8_t type, std::string payload);
        std::mutex _eventsMutex;
        std::vector<Event> _events;

        // --- The writer thread ---
        struct WriteJob {
            enum Kind { Open, Append, Close } kind;
            std::string path;
            std::string bytes;
            std::string nickname;
        };
        void Write(WriteJob job);
        void WriterLoop();
        std::mutex _writerMutex;
        std::condition_variable _writerWake;
        std::vector<WriteJob> _writeJobs;
        bool _writerStop = false;
        std::thread _writer;

        // --- Replay (tick thread) ---
        struct Replay {
            uint64_t entityId = 0;
            std::shared_ptr<const LoadedRecording> recording;
            size_t start  = 0; // the first record replayed (the first pose in the world)
            size_t cursor = 0;
            double t0        = 0.0;
            double startedAt = 0.0;
            bool loop        = false;
            bool translate   = false;
            glm::vec3 offset {0.0f};
            PoseState pose;
            Shared::Entities::PlayerLook look;
            Shared::Entities::PlayerWeapon weapon;
            Shared::Entities::PlayerMount mount;
        };
        void StartReplay(uint64_t senderId, std::shared_ptr<const LoadedRecording> recording, bool loop, bool here);
        void UpdateReplays(double now);
        void RemoveReplay(Replay &replay, const char *why);
        std::vector<Replay> _replays;
        mutable std::mutex _replayIdsMutex;
        std::set<uint64_t> _replayIds;

        std::vector<std::string> OpenPaths() const;

        Framework::Integrations::Server::Instance &_server;
        // Replayed animation messages go to the connections that stream the replay's avatar.
        Player::PresentationRelay _relay {_server};
        Say _say;
        std::shared_ptr<bool> _alive = std::make_shared<bool>(true);
    };
} // namespace AvatarMP::Features::Recording
