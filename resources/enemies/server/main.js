// Enemies example - server script.
// "/enemies [n]" in the chat: a squad of n RDA soldiers (1..8, 3 by default) in a ring around the player,
// shared by everyone nearby (World.spawnNpc: the nearest player's game runs their AI, the others see the
// same soldiers). "/clearenemies": the player's squad removed. The squad's deaths are counted in the chat.

const SOLDIERS = ["rda_soldier_grunt_male_ng", "rda_soldier_grunt_female_ng", "rda_soldier_grunt_elite_male_ng"];
const squads = new Map(); // player key -> {player, npcs: Set}
const ownerOf = new Map(); // npc -> player key
const keyOf = (player) => player.accountId || `id:${player.id}`;

function clear(key) {
    const squad = squads.get(key);
    if (!squad) return 0;
    let n = 0;
    for (const npc of squad.npcs) {
        if (World.removeNpc(npc)) n++;
        ownerOf.delete(npc);
    }
    squads.delete(key);
    return n;
}

Events.onClient("enemies:spawn", (player, payload) => {
    const data = typeof payload === "string" ? JSON.parse(payload || "{}") : payload || {};
    const count = Math.max(1, Math.min(8, Math.floor(Number(data.count) || 3)));
    const at = player.position;
    if (!at) return;
    const key = keyOf(player);
    clear(key);
    const squad = { player, npcs: new Set() };
    for (let i = 0; i < count; i++) {
        // A ring 14 m out, each soldier facing the player (heading: yaw, 0 = +z).
        const angle = (i / count) * Math.PI * 2;
        const x = at.x + Math.sin(angle) * 14, z = at.z + Math.cos(angle) * 14;
        const npc = World.spawnNpc(SOLDIERS[i % SOLDIERS.length], [x, at.y + 1, z], angle + Math.PI);
        squad.npcs.add(npc);
        ownerOf.set(npc, key);
    }
    squads.set(key, squad);
    Chat.sendToPlayer(player, `${count} RDA soldiers around you.`);
    console.log(`[ENEMIES] ${key}: ${count} soldiers`);
});

Events.onClient("enemies:clear", (player) => {
    const n = clear(keyOf(player));
    Chat.sendToPlayer(player, n ? `${n} soldiers removed.` : "No squad of yours.");
});

Events.on("npcDied", (npc) => {
    const key = ownerOf.get(npc);
    const squad = key && squads.get(key);
    if (!squad) return;
    squad.npcs.delete(npc);
    ownerOf.delete(npc);
    // The body stays a while, then goes.
    setTimeout(() => World.removeNpc(npc), 15000);
    Chat.sendToPlayer(squad.player, squad.npcs.size ? `Soldier down: ${squad.npcs.size} left.` : "Squad cleared.");
    if (!squad.npcs.size) squads.delete(key);
});

Events.on("playerDisconnect", (player) => clear(keyOf(player)));

console.log("[ENEMIES] server started");
