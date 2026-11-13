#include "core/server.h"

#include "shared/constants.h"
#include "shared/entities/register_entities.h"
#include "shared/version.h"

#include <logging/logger.h>

int main(int argc, char **argv) {
    Framework::Integrations::Server::InstanceOptions opts;
    opts.bindHost    = "0.0.0.0";
    opts.bindPort    = 27015;
    opts.webBindHost = "0.0.0.0";
    opts.webBindPort = 27016;
    opts.maxPlayers  = 16;
    opts.modName     = "AvatarMP";
    opts.modSlug     = "avatarmp_server";
    opts.gameName    = AvatarMP::Shared::kGameName;
    opts.gameVersion = AvatarMP::Shared::kGameVersion;
    opts.modVersion  = AvatarMP::Version::rel;
#ifdef AVATARMP_RPC_IDENTIFIER_SALT
    opts.rpcIdentifierSalt = AVATARMP_RPC_IDENTIFIER_SALT;
#endif
    opts.enableSignals = true;

    opts.argc = argc;
    opts.argv = argv;

    AvatarMP::Shared::Entities::RegisterEntities();

    AvatarMP::Server server;
    if (const auto result = server.Init(opts); !result) {
        Framework::Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Failed to start server: {}", result.GetError().message);
        return 1;
    }
    server.Run();
    server.Shutdown();
    return 0;
}
