#include "presentation_relay.h"

#include <networking/network_server.h>
#include <networking/replication/replication_manager.h>

namespace AvatarMP::Features::Player {
    size_t PresentationRelay::Relay(const Shared::RPC::AnimationState &message, MafiaNet::PeerGuid sender) {
        auto *net         = _server.GetNetworkingEngine()->GetNetworkServer();
        auto *replication = Replication(_server);
        if (!net || !replication || !message.playerId) {
            return 0;
        }
        const double now = Seconds() * 1000.0;
        std::vector<MafiaNet::PeerGuid> targets;
        bool stale = false;
        {
            std::lock_guard lock(_mutex);
            stale = _audience.Stale(message.playerId, now);
            if (!stale) {
                targets = _audience.Targets(message.playerId, sender);
            }
        }
        if (stale) {
            // Asked outside our lock: StreamingPeers takes the replica manager's.
            auto streaming = replication->StreamingPeers(message.playerId);
            targets        = Shared::Sync::RelayTargets(streaming, sender);
            std::lock_guard lock(_mutex);
            _audience.Set(message.playerId, std::move(streaming), now);
        }
        auto copy = message;
        for (const auto &peer : targets) {
            net->SendRPC(copy, MafiaNet::ToGuid(peer), MafiaNet::Priority::High, MafiaNet::Reliability::UnreliableSequenced, Shared::Net::AnimationPartChannel(message.part));
        }
        return targets.size();
    }
} // namespace AvatarMP::Features::Player
