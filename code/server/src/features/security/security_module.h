#pragma once

#include "health_authority.h"
#include "security_policy.h"

#include "shared/version_policy.h"

#include <mafianet/types.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace AvatarMP {
    class Server;
}

namespace Framework::Networking::Replication {
    class ReplicationManager;
}

namespace AvatarMP::Features::Security {
    // Who may do what (server.json "admins" and "editors", by the proven accountId, never the
    // nickname), how much each connection may send (a token bucket per client -> server message kind,
    // a kick on sustained abuse), which client builds may play (the version gate: a client of another
    // AvatarMP protocol is kicked with a message to update), and the server's own moves of a player
    // (teleports, heals) that the movement and health checks of ServerPlayer let through.
    //
    // Threads: any. The state is behind one mutex, never held across a call into the world or the
    // network; config values are re-read on the tick thread (Update) into atomics.
    class SecurityModule final {
      public:
        // The server console's sender id: every right.
        static constexpr uint64_t kConsole = UINT64_MAX;

        explicit SecurityModule(Server &server);

        SecurityModule(const SecurityModule &)            = delete;
        SecurityModule &operator=(const SecurityModule &) = delete;

        // Tick thread, once a second at most: config re-read.
        void Update();

        // Packet thread.
        void OnPlayerConnect(uint64_t avatarId, MafiaNet::PeerGuid guid, const std::string &accountId, const std::string &nickname);
        void OnPlayerDisconnect(MafiaNet::PeerGuid guid);
        // Packet thread: the client told its build (Shared::RPC::ClientVersion), before or after it
        // joined. Another protocol is kicked at once; a joined client that tells nothing within
        // VersionPolicy::kHelloGraceSeconds is kicked by Update (it predates the check).
        void OnClientVersion(MafiaNet::PeerGuid guid, const Shared::VersionPolicy::PeerVersion &version);
        // This server's own build, as the version gate compares it.
        static Shared::VersionPolicy::PeerVersion ServerVersion();

        // The proven account of an avatar ("" when unknown: the bot, replays).
        std::string AccountOf(uint64_t avatarId) const;
        bool IsAdmin(uint64_t avatarId) const;
        // The same by a proven accountId (the resources' player.accountId: Security.isAdmin in scripts).
        bool IsAdminAccount(const std::string &accountId) const;
        // World editor: admins, and the accounts of server.json "editors" (empty: nobody else).
        bool IsEditor(uint64_t avatarId) const;

        // Whether one more message of `budget` (costing `cost`, 1 a message or its bytes) from this
        // connection goes through. Excess is dropped, logged at most every few seconds; a connection
        // that keeps it up is kicked (server.json "abuse_kick").
        bool Allow(MafiaNet::PeerGuid guid, Budget budget, double cost = 1.0);
        // A malformed message: dropped, counted like an excess one.
        void Reject(MafiaNet::PeerGuid guid, Budget budget, const char *why);

        // The server moved or healed a player (/tp, /revive, spawn, respawn): the next jump or health
        // rise within `seconds` is theirs, not a cheat.
        void GrantTeleport(uint64_t avatarId, double seconds = 3.0);
        bool TeleportGranted(uint64_t avatarId) const;
        void GrantHeal(uint64_t avatarId, double seconds = 3.0);
        bool HealGranted(uint64_t avatarId) const;

        CheckMode MovementMode() const {
            return _movementMode.load(std::memory_order_relaxed);
        }
        CheckMode HealthMode() const {
            return _healthMode.load(std::memory_order_relaxed);
        }
        float HealthRegen() const {
            return _healthRegen.load(std::memory_order_relaxed);
        }
        HealthRules Health() const {
            return {_healthRegen.load(std::memory_order_relaxed), _healthBurst.load(std::memory_order_relaxed), _healthMax.load(std::memory_order_relaxed)};
        }
        // Any thread, any lock held: damage told to a player's game for the server's health
        // (docs/design/health.md), sent once no entity lock is held.
        void SendHealthFix(MafiaNet::PeerGuid owner, uint64_t avatarId, float amount);

        Framework::Networking::Replication::ReplicationManager *Replication() const;

      private:
        struct Connection {
            std::array<TokenBucket, static_cast<size_t>(Budget::Count)> buckets {};
            std::array<uint32_t, static_cast<size_t>(Budget::Count)> droppedSinceLog {};
            std::chrono::steady_clock::time_point loggedAt {};
            AbuseWindow abuse;
            bool kicked              = false;
        };
        struct ClientBuild {
            std::optional<Shared::VersionPolicy::PeerVersion> told;
            std::chrono::steady_clock::time_point seenAt {};
            bool joined  = false;
            bool refused = false;
        };
        struct Account {
            MafiaNet::PeerGuid guid = MafiaNet::UNASSIGNED_PEER_GUID;
            std::string accountId;
            std::string nickname;
        };
        // Under _mutex: counts a dropped message, logs, and says whether to kick.
        bool Dropped(MafiaNet::PeerGuid guid, Connection &connection, Budget budget, const char *why);
        void Kick(MafiaNet::PeerGuid guid, const std::string &reason);
        void RefuseBuild(MafiaNet::PeerGuid guid, const std::string &reason);
        // Tick thread, from Update: joined clients past the grace without a version, kicked.
        void CheckClientBuilds(std::chrono::steady_clock::time_point now);
        bool Listed(const char *key, const std::string &accountId) const;

        Server &_server;
        mutable std::mutex _mutex;
        std::map<MafiaNet::PeerGuid, Connection> _connections;
        std::map<uint64_t, Account> _accounts; // by avatar id
        std::map<MafiaNet::PeerGuid, ClientBuild> _builds;
        std::map<uint64_t, std::chrono::steady_clock::time_point> _teleportGrants, _healGrants;

        std::atomic<CheckMode> _movementMode {CheckMode::Log};
        std::atomic<CheckMode> _healthMode {CheckMode::Log};
        std::atomic<float> _healthRegen {15.0f};
        std::atomic<float> _healthBurst {50.0f};
        std::atomic<float> _healthMax {5000.0f};
        std::atomic<uint32_t> _abuseKick {600};
        std::vector<std::string> _admins, _editors; // under _mutex
        std::chrono::steady_clock::time_point _readAt {};
    };
} // namespace AvatarMP::Features::Security
