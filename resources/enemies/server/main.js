// Enemies example - server script.
// "/enemies [n]" in the chat: a squad of n RDA soldiers (1..8, 3 by default) in a ring around the player,
// shared by everyone nearby (World.spawnNpc: the nearest player's game runs their AI, the others see the
// same soldiers). "/clearenemies": the player's squad removed. The squad's deaths are counted in the chat.
// "/spawn <name> [n]": n of a creature or a machine (an alias below, or any NPC config name of the
// game) in front of the player, part of the same squad.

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

// Short names for "/spawn".
const ALIASES = {
    thanator: "wildlife_thanator",
    colossus: "wildlife_soundcolossus",
    colosse: "wildlife_soundcolossus",
    amp: "rda_ampsuit_cqc_ng",
    exo: "rda_ampsuit_cqc_ng",
    ampsuit: "rda_ampsuit_cqc_ng",
    viperwolf: "wildlife_viperwolf",
    hammerhead: "wildlife_hammerhead",
    hexapede: "wildlife_hexapede",
    direhorse: "wildlife_direhorse",
    nantang: "wildlife_landbat",
    hovercheetah: "wildlife_hovercheetah",
    soldier: "rda_soldier_grunt_male_ng",
    samson: "human_samson",
};

Events.onClient("enemies:spawnOne", (player, payload) => {
    const data = typeof payload === "string" ? JSON.parse(payload || "{}") : payload || {};
    const asked = String(data.name || "").toLowerCase();
    const config = ALIASES[asked] || asked;
    if (!/^[a-z0-9_]{3,96}$/.test(config)) {
        Chat.sendToPlayer(player, `Usage: /spawn <${Object.keys(ALIASES).join("|")}|config> [n]`);
        return;
    }
    const count = Math.max(1, Math.min(6, Math.floor(Number(data.count) || 1)));
    const at = player.position;
    if (!at) return;
    const key = keyOf(player);
    let squad = squads.get(key);
    if (!squad) {
        squad = { player, npcs: new Set() };
        squads.set(key, squad);
    }
    // 25 m away in a row across the player's path (big creatures need room).
    for (let i = 0; i < count; i++) {
        const side = (i - (count - 1) / 2) * 8;
        const npc = World.spawnNpc(config, [at.x + side, at.y + 2, at.z + 25], Math.PI);
        squad.npcs.add(npc);
        ownerOf.set(npc, key);
    }
    Chat.sendToPlayer(player, `${count} ${config} spawned 25 m away. /clearenemies removes them.`);
    console.log(`[ENEMIES] ${key}: ${count} ${config}`);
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
