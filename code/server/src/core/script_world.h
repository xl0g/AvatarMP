#pragma once

#include <v8.h>

#include <cstdint>

namespace AvatarMP {
    class Server;
}

namespace AvatarMP::Features::World {
    class WorldModule;
}

namespace AvatarMP::ScriptWorld {
    // The resources' World object (server scripts), over the server's NPCs (docs/design/world_sync.md):
    //   World.spawnNpc(config, position, heading?, options?) -> npc   position [x, y, z] or {x, y, z};
    //       options.respawn (false): back where it was made, npc_respawn_seconds after its death
    //   World.removeNpc(npc) -> bool (false: unknown)
    //   World.getNpc(npc) -> {position, heading, health} or null
    //   Events.on("npcDied", (npc) => ...)
    // And the Security object: Security.isAdmin(accountId) -> bool (server.json "admins"; pass the
    // proven player.accountId).
    // An npc is a number of the script's own, valid at once (its entity is made on the next tick). Every
    // player near it sees the same NPC, its AI run by the nearest one.
    void Attach(Server &server, Features::World::WorldModule &world);
    // Every runtime (Server::ModuleRegister).
    void Register(v8::Isolate *isolate, v8::Local<v8::Object> global);
} // namespace AvatarMP::ScriptWorld
