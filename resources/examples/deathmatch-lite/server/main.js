// Deathmatch-lite - server script: a free-for-all round on the gamemode API (docs/design/scripting_api.md).
//
// Not started by default: it lives in resources/examples/, outside the folders the server starts. To try it:
//   ln -s examples/deathmatch-lite resources/deathmatch-lite     (then "ensure deathmatch-lite" in the
//                                                                  server console, or a server restart)
//   "/dm start" in the chat (an admin of server.json "admins"), or "dm start" in the server console.
// "/dm stop" ends the round; "/dm" alone tells the score. Tab shows the scoreboard.
//
// Every player in the world when the round starts, and everyone who joins during it, plays: put on a
// spawn point with the loadout, a point per kill, back on a spawn point a few seconds after a death. The
// round ends at the time limit or at the score to win.

const CONFIG = {
    roundSeconds: 300,
    scoreToWin: 10,
    respawnSeconds: 5,
    // The arena: around the server's default NPCs (server.json "world_npcs"). Leaving it is warned about.
    arena: { center: [6520, 109.3, -5605], radius: 120 },
    spawns: [
        [6520, 110.5, -5575, Math.PI],
        [6550, 110.5, -5605, -Math.PI / 2],
        [6520, 110.5, -5635, 0],
        [6490, 110.5, -5605, Math.PI / 2],
        [6545, 110.5, -5580, -2.4],
        [6495, 110.5, -5630, 0.8],
    ],
    loadout: ["weapon_item_assaultrifle_v1", "weapon_item_shotgun_v1", "weapon_item_longbow_v1"],
    // A marker prop at the centre (a prop of resources/models, AvatarMP/props.txt).
    centerProp: "AMP_DUCK",
};

const round = {
    running: false,
    endsAt: 0,
    timer: null,
    scores: new Map(), // player id -> {name, kills, deaths}
    arenaZone: 0,
    prop: 0,
};

const keyOf = (player) => player.id;
const nameOf = (player) => (player && Players.getName(player)) || "someone";

function randomSpawn() {
    const s = CONFIG.spawns[Math.floor(Math.random() * CONFIG.spawns.length)];
    return { at: [s[0], s[1], s[2]], heading: s[3] };
}

function entry(player) {
    let e = round.scores.get(keyOf(player));
    if (!e) {
        e = { name: nameOf(player), kills: 0, deaths: 0 };
        round.scores.set(keyOf(player), e);
    }
    return e;
}

function ranking() {
    return [...round.scores.values()].sort((a, b) => b.kills - a.kills || a.deaths - b.deaths);
}

function pushScoreboard() {
    const rows = ranking().map((e, i) => [String(i + 1), e.name, String(e.kills), String(e.deaths)]);
    UI.scoreboard(null, { title: `Deathmatch - first to ${CONFIG.scoreToWin}`, columns: ["#", "Player", "Kills", "Deaths"], rows });
    const leader = ranking()[0];
    UI.showText(null, "dm:leader", leader ? `Leader: ${leader.name} (${leader.kills})` : "", { x: 0.02, y: 0.06, size: 22, align: "left", color: "#9fe8ff" });
}

function join(player) {
    entry(player);
    const { at, heading } = randomSpawn();
    Players.respawn(player, at, heading);
    for (const weapon of CONFIG.loadout) Players.giveWeapon(player, weapon);
    UI.timer(player, Math.max(1, Math.round((round.endsAt - Date.now()) / 1000)), { label: "Deathmatch" });
    UI.marker(player, "dm:center", CONFIG.arena.center, { text: "Arena", color: "#ff7a5a", range: 1000 });
    UI.centerMessage(player, "Deathmatch", { subtitle: `First to ${CONFIG.scoreToWin} kills. Tab: scores.`, duration: 4 });
    pushScoreboard();
}

function start() {
    if (round.running) return "A round is already running.";
    round.running = true;
    round.scores.clear();
    round.endsAt = Date.now() + CONFIG.roundSeconds * 1000;
    round.timer = setTimeout(() => finish("Time is up"), CONFIG.roundSeconds * 1000);
    round.arenaZone = Zones.sphere(CONFIG.arena.center, CONFIG.arena.radius);
    round.prop = World.spawnProp(CONFIG.centerProp, CONFIG.arena.center, 0, { scale: 2 });
    for (const player of Players.all()) join(player);
    console.log(`[DM] round started: ${Players.all().length} players`);
    return "Round started.";
}

function finish(reason) {
    if (!round.running) return "No round is running.";
    round.running = false;
    clearTimeout(round.timer);
    Zones.remove(round.arenaZone);
    World.removeProp(round.prop);
    const winner = ranking()[0];
    pushScoreboard();
    UI.timer(null, null);
    UI.removeMarker(null, "dm:center");
    UI.hideText(null, "dm:leader");
    UI.showScoreboard(null, true);
    UI.centerMessage(null, winner ? `${winner.name} wins` : "Round over", { subtitle: `${reason}.`, duration: 8, color: "#ffd75a" });
    setTimeout(() => UI.showScoreboard(null, false), 8000);
    console.log(`[DM] round over (${reason}): ${winner ? winner.name : "nobody"} wins`);
    return "Round ended.";
}

function command(player, args) {
    const word = (args[0] || "").toLowerCase();
    if (word === "start" || word === "stop") {
        if (player && !Security.isAdmin(player.accountId)) return "Only admins can start or stop a round.";
        return word === "start" ? start() : finish("Stopped by an admin");
    }
    if (!round.running) return "No round is running. An admin starts one with /dm start.";
    const left = Math.max(0, Math.round((round.endsAt - Date.now()) / 1000));
    return `${ranking().map((e) => `${e.name} ${e.kills}`).join(", ") || "No score yet"} - ${left} s left`;
}

// "/dm ..." from the client script (client/main.js), and "dm ..." typed in the server console.
Events.onClient("dm:command", (player, payload) => {
    const data = typeof payload === "string" ? JSON.parse(payload || "{}") : payload || {};
    const args = Array.isArray(data.args) ? data.args.map(String).slice(0, 4) : [];
    Chat.sendToPlayer(player, command(player, args));
});
Events.on("consoleCommand", (cmd, args) => {
    if (cmd === "dm") console.log(`[DM] ${command(null, args || [])}`);
});

// Players who arrive during a round play at once.
Events.on("playerReady", (player) => {
    if (round.running) setTimeout(() => round.running && join(player), 2000);
});

Events.on("playerDeath", (victim, killer, weapon) => {
    if (!round.running) return;
    entry(victim).deaths++;
    if (killer && killer.id !== victim.id) {
        const k = entry(killer);
        k.kills++;
        UI.notify(null, `${nameOf(killer)} killed ${nameOf(victim)}`, { color: "#ffb08a" });
        UI.notify(killer, `+1 (${k.kills}/${CONFIG.scoreToWin})`, { color: "#9fffb0", duration: 2 });
        if (k.kills >= CONFIG.scoreToWin) {
            pushScoreboard();
            finish(`${k.name} reached ${CONFIG.scoreToWin} kills`);
            return;
        }
    } else {
        UI.notify(null, `${nameOf(victim)} died`);
    }
    pushScoreboard();
    UI.centerMessage(victim, "You died", { subtitle: `Back in ${CONFIG.respawnSeconds} s`, duration: CONFIG.respawnSeconds, color: "#ff6a5a" });
    setTimeout(() => {
        if (!round.running || !Players.get(victim)) return;
        const { at, heading } = randomSpawn();
        Players.respawn(victim, at, heading);
        for (const w of CONFIG.loadout) Players.giveWeapon(victim, w);
    }, CONFIG.respawnSeconds * 1000);
});

Events.on("zoneLeave", (zone, player) => {
    if (round.running && zone === round.arenaZone) {
        UI.centerMessage(player, "Back to the arena", { subtitle: "Out of bounds", duration: 3, color: "#ffd75a" });
    }
});

Events.on("playerDisconnect", (player) => {
    if (round.running) pushScoreboard();
});

Events.on("resourceStop", (name) => {
    if (name === "deathmatch-lite" && round.running) finish("The gamemode stopped");
});

console.log("[DM] deathmatch-lite loaded: /dm start (admins) or \"dm start\" in the server console");
