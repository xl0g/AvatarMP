#include "security_module.h"

#include "core/module_support.h"
#include "core/server.h"

#include "shared/protocol_version.h"
#include "shared/rpc/damage.h"
#include "shared/version.h"

#include <logging/logger.h>
#include <networking/connection.h>
#include <networking/network_server.h>
#include <networking/replication/world.h>
#include <nlohmann/json.hpp>

#include <algorithm>

namespace AvatarMP::Features::Security {
    namespace {
        using Clock = std::chrono::steady_clock;

        std::vector<std::string> Strings(const nlohmann::json &list) {
            std::vector<std::string> out;
            if (list.is_array()) {
                for (const auto &entry : list) {
                    if (entry.is_string() && !entry.get<std::string>().empty()) {
                        out.push_back(entry.get<std::string>());
                    }
                }
            }
            return out;
        }
    } // namespace

    SecurityModule::SecurityModule(Server &server): _server(server) {
        _readAt = Clock::time_point {};
        Update();
    }

    void SecurityModule::Update() {
        const auto now = Clock::now();
        if (now - _readAt < std::chrono::seconds(1)) {
            return;
        }
        _readAt = now;
        CheckClientBuilds(now);
        const auto config = _server.GetModConfig();
        _movementMode.store(ModeOf(config.Get<std::string>("movement_check")), std::memory_order_relaxed);
        _healthMode.store(ModeOf(config.Get<std::string>("health_check")), std::memory_order_relaxed);
        _healthRegen.store(static_cast<float>(std::max(0.0, config.Get<double>("health_regen"))), std::memory_order_relaxed);
        _healthBurst.store(static_cast<float>(std::max(0.0, config.Get<double>("health_burst"))), std::memory_order_relaxed);
        _healthMax.store(static_cast<float>(std::clamp(config.Get<double>("health_max"), 1.0, 1.0e6)), std::memory_order_relaxed);
        _abuseKick.store(static_cast<uint32_t>(std::max(0.0, config.Get<double>("abuse_kick"))), std::memory_order_relaxed);
        auto admins  = Strings(config.Get<nlohmann::json>("admins"));
        auto editors = Strings(config.Get<nlohmann::json>("editors"));
        std::lock_guard lock(_mutex);
        _admins  = std::move(admins);
        _editors = std::move(editors);
        // Grants long past: forgotten.
        for (auto *grants : {&_teleportGrants, &_healGrants}) {
            std::erase_if(*grants, [&](const auto &entry) {
                return entry.second < now;
            });
        }
    }

    void SecurityModule::OnPlayerConnect(uint64_t avatarId, MafiaNet::PeerGuid guid, const std::string &accountId, const std::string &nickname) {
        std::lock_guard lock(_mutex);
        _accounts[avatarId] = {guid, accountId, nickname};
        _connections[guid]  = Connection {};
        auto &build         = _builds[guid];
        build.joined        = true;
        build.seenAt        = Clock::now();
    }

    void SecurityModule::OnPlayerDisconnect(MafiaNet::PeerGuid guid) {
        std::lock_guard lock(_mutex);
        _connections.erase(guid);
        _builds.erase(guid);
        std::erase_if(_accounts, [&](const auto &entry) {
            return entry.second.guid == guid;
        });
    }

    Shared::VersionPolicy::PeerVersion SecurityModule::ServerVersion() {
        return {Shared::kProtocolVersion, AvatarMP::Version::rel};
    }

    void SecurityModule::OnClientVersion(MafiaNet::PeerGuid guid, const Shared::VersionPolicy::PeerVersion &version) {
        const auto refusal = Shared::VersionPolicy::Refusal(ServerVersion(), version);
        {
            std::lock_guard lock(_mutex);
            auto &build = _builds[guid];
            if (build.refused) {
                return;
            }
            const bool first = !build.told;
            build.told       = version;
            build.refused    = refusal.has_value();
            if (!build.joined) {
                build.seenAt = Clock::now();
            }
            if (first && !refusal) {
                Framework::Logging::GetLogger("Security")->info("Connection {} runs {}", static_cast<uint64_t>(guid), Shared::VersionPolicy::Describe(version));
            }
        }
        if (refusal) {
            RefuseBuild(guid, *refusal);
        }
    }

    void SecurityModule::CheckClientBuilds(Clock::time_point now) {
        const auto grace = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(Shared::VersionPolicy::kHelloGraceSeconds));
        std::vector<MafiaNet::PeerGuid> silent;
        {
            std::lock_guard lock(_mutex);
            for (auto it = _builds.begin(); it != _builds.end();) {
                auto &build = it->second;
                if (build.joined && !build.told && !build.refused && now - build.seenAt > grace) {
                    build.refused = true;
                    silent.push_back(it->first);
                }
                // A version told by a connection that never joined (it left while loading): forgotten.
                if (!build.joined && now - build.seenAt > std::chrono::minutes(10)) {
                    it = _builds.erase(it);
                    continue;
                }
                ++it;
            }
        }
        const auto reason = Shared::VersionPolicy::Refusal(ServerVersion(), std::nullopt);
        for (const auto guid : silent) {
            RefuseBuild(guid, reason.value_or("Your AvatarMP version does not match the server's."));
        }
    }

    void SecurityModule::RefuseBuild(MafiaNet::PeerGuid guid, const std::string &reason) {
        Framework::Logging::GetLogger("Security")->warn("Connection {} refused: {}", static_cast<uint64_t>(guid), reason);
        _server.PostToTick([this, guid, reason]() {
            if (auto *net = _server.GetNetworkingEngine()->GetNetworkServer()) {
                net->KickPlayer(MafiaNet::ToGuid(guid), Framework::Networking::DisconnectionReason::KICKED_CUSTOM, reason);
            }
        });
    }

    std::string SecurityModule::AccountOf(uint64_t avatarId) const {
        std::lock_guard lock(_mutex);
        const auto it = _accounts.find(avatarId);
        return it == _accounts.end() ? std::string() : it->second.accountId;
    }

    // Under _mutex.
    bool SecurityModule::Listed(const char *key, const std::string &accountId) const {
        const auto &list = std::string_view(key) == "admins" ? _admins : _editors;
        return !accountId.empty() && std::find(list.begin(), list.end(), accountId) != list.end();
    }

    bool SecurityModule::IsAdmin(uint64_t avatarId) const {
        if (avatarId == kConsole) {
            return true;
        }
        std::lock_guard lock(_mutex);
        const auto it = _accounts.find(avatarId);
        return it != _accounts.end() && Listed("admins", it->second.accountId);
    }

    bool SecurityModule::IsAdminAccount(const std::string &accountId) const {
        std::lock_guard lock(_mutex);
        return Listed("admins", accountId);
    }

    bool SecurityModule::IsEditor(uint64_t avatarId) const {
        if (avatarId == kConsole) {
            return true;
        }
        std::lock_guard lock(_mutex);
        const auto it = _accounts.find(avatarId);
        return it != _accounts.end() && (Listed("admins", it->second.accountId) || Listed("editors", it->second.accountId));
    }

    bool SecurityModule::Allow(MafiaNet::PeerGuid guid, Budget budget, double cost) {
        const auto now  = Clock::now();
        bool kick      = false;
        {
            std::lock_guard lock(_mutex);
            Connection &connection = _connections[guid];
            if (connection.kicked) {
                return false;
            }
            if (connection.buckets[static_cast<size_t>(budget)].Take(now, RateOf(budget), cost)) {
                return true;
            }
            kick = Dropped(guid, connection, budget, "over its rate");
        }
        if (kick) {
            Kick(guid, "Too many messages");
        }
        return false;
    }

    void SecurityModule::Reject(MafiaNet::PeerGuid guid, Budget budget, const char *why) {
        bool kick = false;
        {
            std::lock_guard lock(_mutex);
            Connection &connection = _connections[guid];
            if (connection.kicked) {
                return;
            }
            kick = Dropped(guid, connection, budget, why);
        }
        if (kick) {
            Kick(guid, "Malformed messages");
        }
    }

    bool SecurityModule::Dropped(MafiaNet::PeerGuid guid, Connection &connection, Budget budget, const char *why) {
        const auto now = Clock::now();
        ++connection.droppedSinceLog[static_cast<size_t>(budget)];
        const bool overLimit = connection.abuse.Count(now, _abuseKick.load(std::memory_order_relaxed));
        if (now - connection.loggedAt >= kLogEvery) {
            connection.loggedAt = now;
            std::string nickname = "?";
            for (const auto &[id, account] : _accounts) {
                if (account.guid == guid) {
                    nickname = account.nickname;
                }
            }
            std::string counts;
            for (size_t i = 0; i < connection.droppedSinceLog.size(); ++i) {
                if (connection.droppedSinceLog[i]) {
                    counts += fmt::format("{}{} {}", counts.empty() ? "" : ", ", connection.droppedSinceLog[i], kRates[i].name);
                    connection.droppedSinceLog[i] = 0;
                }
            }
            Framework::Logging::GetLogger("Security")->warn("{}: dropped {} (last: {} {})", nickname, counts, kRates[static_cast<size_t>(budget)].name, why);
        }
        if (overLimit) {
            connection.kicked = true;
            return true;
        }
        return false;
    }

    void SecurityModule::Kick(MafiaNet::PeerGuid guid, const std::string &reason) {
        Framework::Logging::GetLogger("Security")->warn("Connection {} kicked: {} (server.json \"abuse_kick\")", static_cast<uint64_t>(guid), reason);
        _server.PostToTick([this, guid, reason]() {
            if (auto *net = _server.GetNetworkingEngine()->GetNetworkServer()) {
                net->KickPlayer(MafiaNet::ToGuid(guid), Framework::Networking::DisconnectionReason::KICKED_CUSTOM, reason);
            }
        });
    }

    void SecurityModule::GrantTeleport(uint64_t avatarId, double seconds) {
        std::lock_guard lock(_mutex);
        _teleportGrants[avatarId] = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
    }

    bool SecurityModule::TeleportGranted(uint64_t avatarId) const {
        std::lock_guard lock(_mutex);
        const auto it = _teleportGrants.find(avatarId);
        return it != _teleportGrants.end() && Clock::now() < it->second;
    }

    void SecurityModule::GrantHeal(uint64_t avatarId, double seconds) {
        std::lock_guard lock(_mutex);
        _healGrants[avatarId] = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
    }

    bool SecurityModule::HealGranted(uint64_t avatarId) const {
        std::lock_guard lock(_mutex);
        const auto it = _healGrants.find(avatarId);
        return it != _healGrants.end() && Clock::now() < it->second;
    }

    void SecurityModule::SendHealthFix(MafiaNet::PeerGuid owner, uint64_t avatarId, float amount) {
        if (owner == MafiaNet::UNASSIGNED_PEER_GUID || !(amount > 0.0f)) {
            return;
        }
        Framework::Networking::Replication::World::WhenNoneHeld([this, owner, avatarId, amount]() {
            auto *net = _server.GetNetworkingEngine()->GetNetworkServer();
            if (!net) {
                return;
            }
            Shared::RPC::Damage damage;
            damage.targetId = avatarId;
            damage.sourceId = 0;
            damage.amount   = amount;
            net->SendRPC(damage, MafiaNet::ToGuid(owner));
        });
    }

    Framework::Networking::Replication::ReplicationManager *SecurityModule::Replication() const {
        return AvatarMP::Replication(_server);
    }
} // namespace AvatarMP::Features::Security
