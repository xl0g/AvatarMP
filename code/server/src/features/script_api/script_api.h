#pragma once

#include <v8.h>

#include <cstdint>
#include <string>

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::World {
    class WorldModule;
}

namespace AvatarMP::Features::ScriptApi {
    // The gamemode API of the resources' server scripts (docs/design/scripting_api.md), beside the World
    // and Security objects of core/script_world.h:
    //   Players  all, get, byAccount, byName, getName, getPosition, getHeading, getHealth, isAlive,
    //            teleport, heal, revive, respawn, kill, damage, setHealth, giveWeapon, giveAmmo, giveItems,
    //            setTeam, getTeam, inTeam, setForm, getForm (docs/design/forms.md),
    //            playEmote, stopEmote (docs/re/emotes.md)
    //   World    spawnProp, removeProp, moveProp, getProp,
    //            setTime, setWeather, setPopulation
    //   Zones    sphere, box, remove, contains, players
    //   UI       notify, centerMessage, showText, hideText, timer, marker, removeMarker, scoreboard,
    //            showScoreboard, clear: each (target, ...) with target a player, an id, an array of them,
    //            or null for everyone; the client's UI call of the same name runs on their game.
    // Events: playerDamage(victim, attacker, amount, weapon), playerDeath(victim, killer, weapon),
    // playerSpawn(player), zoneEnter(zone, player), zoneLeave(zone, player).
    //
    // Every state change is the server's: a script asks, the player's own game is told (RPC) and the
    // security module is told to expect it (teleport, heal grants).
    void Attach(Server &server, World::WorldModule &world);
    // Every runtime (Server::ModuleRegister), after ScriptWorld::Register (World is extended).
    void Register(v8::Isolate *isolate, v8::Local<v8::Object> global);
    // Tick thread: deaths and spawns found from the replicated health, zones from the positions.
    void Update();
    // Packet thread: the player's avatar is gone.
    void OnPlayerDisconnect(uint64_t playerId);
    // Any thread: a PvP hit the server forwarded to the victim's game (features/combat).
    void NotifyDamage(uint64_t attacker, uint64_t victim, float amount);
    // Any thread: the team a script gave that player ("" when none), for rules that want it.
    std::string TeamOf(uint64_t playerId);
} // namespace AvatarMP::Features::ScriptApi
