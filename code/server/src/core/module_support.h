#pragma once

#include <integrations/server/instance.h>
#include <networking/network_server.h>
#include <networking/replication/replication_manager.h>

#include <chrono>
#include <functional>
#include <string>

// The few primitives every server module uses and none of them owns. Stateless: a module's state
// lives on the module.
namespace AvatarMP {
    // A line to everyone in the chat, as "Server" (features/commands owns it; other modules are
    // handed it as a callback, like features/recording).
    using Say = std::function<void(const std::string &)>;

    inline Framework::Networking::Replication::ReplicationManager *Replication(Framework::Integrations::Server::Instance &server) {
        auto *net = server.GetNetworkingEngine()->GetNetworkServer();
        return net ? net->GetReplicationManager() : nullptr;
    }

    inline double Seconds() {
        return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    }
} // namespace AvatarMP
