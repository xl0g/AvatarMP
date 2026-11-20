#include "core/server.h"

#include "shared/constants.h"
#include "shared/entities/register_entities.h"
#include "shared/version.h"

#include <logging/logger.h>
#include <nlohmann/json.hpp>
#include <utils/config_schema.h>

int main(int argc, char **argv) {
    Framework::Integrations::Server::InstanceOptions opts;
    opts.bindHost    = "0.0.0.0";
    opts.bindPort    = 27015;
    // The HTTP API (GET /avatarmp, POST /avatarmp/report, /avatarmp/test) is served on the game
    // port over TCP: the Framework has no separate web port.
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
    // The session's rules (server.json "mod"), sent to every player (Shared::RPC::GameRules).
    using Framework::Utils::ConfigField;
    using Framework::Utils::ConfigFieldType;
    opts.modConfigSchema = {
        ConfigField {"pvp", ConfigFieldType::Bool, true, false, false, {}, "Shots and arrows hurt other players"},
        ConfigField {"pvp_shot_scale", ConfigFieldType::Number, 0.3, false, false, {}, "Share of a gun's normal damage between players"},
        ConfigField {"pvp_arrow_damage", ConfigFieldType::Number, 20.0, false, false, {}, "Health an arrow takes from another player"},
        ConfigField {"hud", ConfigFieldType::Bool, true, false, false, {}, "The game's HUD shown"},
        ConfigField {"time_hour", ConfigFieldType::Number, -1.0, false, false, {}, "World time of day for everyone (0-24); negative leaves each game its own"},
        ConfigField {"time_frozen", ConfigFieldType::Bool, false, false, false, {}, "Time stopped at time_hour"},
        ConfigField {"ambient_npcs", ConfigFieldType::Bool, true, false, false, {}, "The game's ambient NPCs"},
        ConfigField {"spawn", ConfigFieldType::Json, nlohmann::json::array(), false, false, {}, "[x, y, z, heading]: where players are put on entering the world; empty: where their game puts them"},
        ConfigField {"loadout", ConfigFieldType::Json,
            nlohmann::json::array({"weapon_item_longbow_v1", "weapon_item_assaultrifle_v1", "weapon_item_shotgun_v1", "weapon_item_precisionrifle_v1", "weapon_item_heavybow_base", "weapon_item_shortbow_base"}), false, false, {},
            "Weapon items given on entering the world (the first three are equipped); every ammo comes with them"},
    };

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
