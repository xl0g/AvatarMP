#pragma once

#include "core/module_support.h"

#include "shared/net/channels.h"
#include "shared/rpc/animation_state.h"
#include "shared/sync/relay_audience.h"

#include <mafianet/types.h>

#include <cstdint>
#include <mutex>

namespace AvatarMP::Features::Player {
    // Relays a player's lossy presentation messages (AnimationState) only to the connections that have
    // that player streamed in (docs/design/sync.md, P1), each part on its own ordering channel
    // (shared/net/channels.h), unreliable sequenced. The audience is cached per player
    // (Shared::Sync::RelayAudienceCache). Any thread outside a world handle's scope (the packet
    // thread's RPC handlers, the tick between handles).
    class PresentationRelay final {
      public:
        explicit PresentationRelay(Framework::Integrations::Server::Instance &server): _server(server) {}

        // `sender`: the connection the message came from (none for the server's own: bot, replays).
        // Returns the number of connections it went to.
        size_t Relay(const Shared::RPC::AnimationState &message, MafiaNet::PeerGuid sender = MafiaNet::UNASSIGNED_PEER_GUID);

      private:
        Framework::Integrations::Server::Instance &_server;
        std::mutex _mutex;
        Shared::Sync::RelayAudienceCache<uint64_t, MafiaNet::PeerGuid> _audience;
    };
} // namespace AvatarMP::Features::Player
