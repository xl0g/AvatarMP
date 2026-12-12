#include <cstdlib>
#include "core/server.h"
#include "features/security/server_player.h"

#include <memory>

#include "shared/constants.h"
#include "shared/register_entities.h"
#include "shared/streamed_assets_policy.h"
#include "shared/version.h"

#include <logging/logger.h>
#include <networking/replication/entity_registry.h>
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
    // Resources' props/ and mods/ folders reach every client as asset paks (docs/design/streamed_assets.md).
    opts.assetPakPolicy = std::make_shared<AvatarMP::Shared::StreamedAssetPolicy>();
    // Resources reloaded when their files change, on the server and on every client
    // (scripts/run_server.sh sets it; leave it unset on a public server).
    opts.developmentMode = std::getenv("AVATARMP_DEV_RESOURCES") != nullptr;
    // The session's rules (server.json "mod"), sent to every player (Shared::RPC::GameRules).
    using Framework::Utils::ConfigField;
    using Framework::Utils::ConfigFieldType;
    opts.modConfigSchema = {
        ConfigField {"pvp", ConfigFieldType::Bool, true, false, false, {}, "Shots and arrows hurt other players"},
        ConfigField {"pvp_shot_scale", ConfigFieldType::Number, 0.3, false, false, {}, "Share of a gun's normal damage between players"},
        ConfigField {"pvp_arrow_damage", ConfigFieldType::Number, 20.0, false, false, {}, "Health an arrow takes from another player"},
        ConfigField {"pvp_hostile", ConfigFieldType::String, std::string("never"), false, false, {"never", "always"},
            "Other players to a player's reticle: never (friends, green: freeroam) or always (enemies, red: deathmatch; needs pvp). RulesModule::SetPvpHostile changes it live"},
        ConfigField {"hud", ConfigFieldType::Bool, true, false, false, {}, "The game's HUD shown"},
        ConfigField {"time_hour", ConfigFieldType::Number, -1.0, false, false, {}, "World time of day for everyone (0-24); negative leaves each game its own"},
        ConfigField {"time_frozen", ConfigFieldType::Bool, false, false, false, {}, "Time stopped at time_hour"},
        ConfigField {"ambient_npcs", ConfigFieldType::Bool, true, false, false, {}, "The game's ambient NPCs"},
        ConfigField {"weather", ConfigFieldType::String, std::string("free"), false, false, {}, "The world's weather for everyone: good, overcast, clearing, rain, storm, or free (each game's own); /weather changes it"},
        ConfigField {"world_population", ConfigFieldType::String, std::string("native"), false, false, {}, "Who peoples the world: native (each player's game: wildlife, villagers, enemies, base staff, not shared) or server (only world_npcs)"},
        ConfigField {"native_population", ConfigFieldType::Json, nlohmann::json::array({"wildlife", "navi", "resistance", "rda", "other", "decor", "ambient"}), false, false, {},
            "With world_population native: the kinds of the game's own population let in (wildlife, navi, resistance, rda, other, decor, ambient); /population changes it"},
        // Permissions go by accountId, the one id a client cannot choose: the log has it when a player
        // joins ("Player <nick> joined (account <id>)"). Put yours in "admins", then restart.
        ConfigField {"admins", ConfigFieldType::Json, nlohmann::json::array(), false, false, {},
            "accountIds with every right: /tp, /heal and /revive of anyone, /setspawn, /time, /weather, /population, /rec, /bot, the world editor. "
            "The log shows a joining player's accountId. The server console has every right"},
        ConfigField {"editors", ConfigFieldType::Json, nlohmann::json::array(), false, false, {},
            "accountIds allowed to edit the world in game besides the admins (NPCs and props put, moved, removed; kept in world.json); empty: admins only"},
        ConfigField {"player_heal", ConfigFieldType::Bool, false, false, false, {}, "Players may /heal and /revive themselves (else admins only)"},
        ConfigField {"pvp_max_hit", ConfigFieldType::Number, 200.0, false, false, {}, "Most health one hit between players may take; larger claims are refused"},
        ConfigField {"pvp_max_distance", ConfigFieldType::Number, 600.0, false, false, {}, "Farthest (metres) a player may hit another from"},
        ConfigField {"npc_max_hit", ConfigFieldType::Number, 2000.0, false, false, {}, "Most health one hit may take off a server NPC"},
        ConfigField {"movement_check", ConfigFieldType::String, std::string("log"), false, false, {"off", "log", "enforce"},
            "Players' speed per movement kind and teleports the server did not make: off, log (warn in the log), enforce (put them back). "
            "enforce also puts back the game's own fast travel and /tpm"},
        ConfigField {"health_check", ConfigFieldType::String, std::string("log"), false, false, {"off", "log", "enforce"},
            "Server-owned health (docs/design/health.md): off (each game's own), log (the server keeps its own health beside and warns where it differs), "
            "enforce (everyone sees the server's health; PvP and script damage and deaths are decided by the server; a game above it is put back)"},
        ConfigField {"health_regen", ConfigFieldType::Number, 15.0, false, false, {}, "Health a second a player may regain on their own (health_check)"},
        ConfigField {"health_burst", ConfigFieldType::Number, 50.0, false, false, {}, "Most regained health a player may take at once (a healing item), refilled at health_regen (health_check)"},
        ConfigField {"health_max", ConfigFieldType::Number, 5000.0, false, false, {}, "Highest health or maximum health a player's game may report (health_check)"},
        ConfigField {"abuse_kick", ConfigFieldType::Number, 600.0, false, false, {},
            "Messages over their rate (or malformed) within 10 s that get a connection kicked; 0: never"},
        ConfigField {"world_npcs", ConfigFieldType::Json, nlohmann::json::array(), false, false, {},
            "NPCs the server puts in the world, every player sees the same: [{\"config\": name, \"position\": [x, y, z], \"heading\": radians}]"},
        ConfigField {"spawn", ConfigFieldType::Json, nlohmann::json::array(), false, false, {}, "[x, y, z, heading]: where players are put on entering the world; empty: where their game puts them"},
        ConfigField {"loadout", ConfigFieldType::Json,
            nlohmann::json::array({"weapon_item_longbow_v1", "weapon_item_assaultrifle_v1", "weapon_item_shotgun_v1", "weapon_item_precisionrifle_v1", "weapon_item_heavybow_base", "weapon_item_shortbow_base"}), false, false, {},
            "Weapon items given on entering the world (the first three are equipped); every ammo comes with them"},
        // Proximity voice (docs/design/voice.md). voice, voice_mode and voice_range reach the clients (replicated).
        ConfigField {"voice", ConfigFieldType::Bool, true, false, true, {}, "Proximity voice chat between players"},
        ConfigField {"voice_mode", ConfigFieldType::String, std::string("any"), false, true, {"any", "push_to_talk", "voice_activity"},
            "How players may open their microphone: any (their choice), push_to_talk (a held key only) or voice_activity (open mic only)"},
        ConfigField {"voice_range", ConfigFieldType::Number, 30.0, false, true, {}, "Metres a normal voice carries (it fades out to silence there)"},
        ConfigField {"voice_whisper_range", ConfigFieldType::Number, 5.0, false, false, {}, "Metres a whisper carries"},
        ConfigField {"voice_shout_range", ConfigFieldType::Number, 60.0, false, false, {}, "Metres a shout carries (at most the players' streaming range, 400)"},
    };

    opts.argc = argc;
    opts.argv = argv;

    AvatarMP::Shared::Entities::RegisterEntities();
    // The server's own player leaf: what clients report is checked (features/security).
    Framework::Networking::Replication::EntityRegistry::Get().Register<AvatarMP::Features::Security::ServerPlayer>(AvatarMP::Shared::Entities::PlayerEntity::kTypeName);

    AvatarMP::Server server;
    if (const auto result = server.Init(opts); !result) {
        Framework::Logging::GetLogger(FRAMEWORK_INNER_SERVER)->error("Failed to start server: {}", result.GetError().message);
        return 1;
    }
    server.Run();
    server.Shutdown();
    return 0;
}
