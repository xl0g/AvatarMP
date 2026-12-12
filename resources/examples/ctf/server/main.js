// Capture the flag - server script: two teams, a flag at each base, on the gamemode API
// (docs/design/scripting_api.md; the flags are carried with World.attachProp).
//
// Not started by default: it lives in resources/examples/, outside the folders the server starts. To try it:
//   ln -s examples/ctf resources/ctf     (then "ensure ctf" in the server console, or a server restart)
//   "/ctf start" in the chat (an admin of server.json "admins"), or "ctf start" in the server console.
// "/ctf stop" ends the round; "/ctf" alone tells the score. Tab shows the scoreboard.
//
// Rules: touch the enemy flag to take it (it rides on your back); bring it to your own base while your own
// flag is home to score. A carrier who dies drops the flag where they fell: it goes home after
// CONFIG.returnSeconds, or at once when one of its own team touches it. First to CONFIG.capturesToWin, or
// the most captures at the time limit.

const CONFIG = {
    roundSeconds: 600,
    capturesToWin: 3,
    respawnSeconds: 5,
    returnSeconds: 30,
    touchRadius: 3, // metres: how close a player must come to a flag to take or return it
    baseRadius: 4, // metres around a base: where a carried enemy flag is scored
    // The flag on the carrier's back: a skeleton bone and an offset in its axes (metres; rotation x, y, z, w).
    carryBone: "C_spine_04",
    carryOffset: { position: [0, 0, -0.35], rotation: [0, 0, 0, 1] },
    loadout: ["weapon_item_assaultrifle_v1", "weapon_item_longbow_v1"],
    // Bases: around the server's default NPCs (server.json "world_npcs"), 80 m apart. The flag is a prop of
    // resources/models or the game (AvatarMP/props.txt).
    teams: {
        red: {
            name: "Red",
            color: "#ff5a5a",
            base: [6480, 110.5, -5605],
            heading: Math.PI / 2,
            flagProp: "AMP_DUCK",
            flagScale: 1,
        },
        blue: {
            name: "Blue",
            color: "#5aa8ff",
            base: [6560, 110.5, -5605],
            heading: -Math.PI / 2,
            flagProp: "AMP_DUCK",
            flagScale: 1,
        },
    },
};

const TEAMS = Object.keys(CONFIG.teams);
const other = (team) => (team === TEAMS[0] ? TEAMS[1] : TEAMS[0]);

const round = {
    running: false,
    endsAt: 0,
    timer: null,
    loop: null,
    captures: {}, // team -> captures
    stats: new Map(), // player id -> {name, team, captures, kills, deaths}
    flags: {}, // team -> flag (below)
};

// A flag: its prop, where it is ("home", "carried", "dropped"), the carrier, the zone it can be touched in.
function newFlag(team) {
    const t = CONFIG.teams[team];
    return {
        team,
        prop: World.spawnProp(t.flagProp, t.base, t.heading, { scale: t.flagScale }),
        state: "home",
        carrier: 0,
        carrierAt: t.base,
        at: t.base,
        zone: Zones.sphere(t.base, CONFIG.touchRadius),
        returnTimer: null,
    };
}

const nameOf = (player) => (player && Players.getName(player)) || "someone";
const idOf = (player) => (typeof player === "object" && player ? player.id : player);
const teamName = (team) => CONFIG.teams[team].name;
const asArray = (p) => (Array.isArray(p) ? p : [p.x, p.y, p.z]);

function stat(player) {
    const id = idOf(player);
    let s = round.stats.get(id);
    if (!s) {
        s = { name: nameOf(player), team: Players.getTeam(player), captures: 0, kills: 0, deaths: 0 };
        round.stats.set(id, s);
    }
    s.team = Players.getTeam(player) || s.team;
    return s;
}

function pushScore() {
    const rows = [...round.stats.values()]
        .sort((a, b) => (a.team || "").localeCompare(b.team || "") || b.captures - a.captures || b.kills - a.kills)
        .map((s) => [s.team ? teamName(s.team) : "-", s.name, String(s.captures), String(s.kills), String(s.deaths)]);
    UI.scoreboard(null, {
        title: `Capture the flag - first to ${CONFIG.capturesToWin}`,
        columns: ["Team", "Player", "Captures", "Kills", "Deaths"],
        rows,
    });
    const [a, b] = TEAMS;
    UI.showText(null, "ctf:score", `${teamName(a)} ${round.captures[a]}  -  ${round.captures[b]} ${teamName(b)}`, {
        x: 0.5, y: 0.08, size: 26, align: "center", color: "#ffffff",
    });
}

function flagMarker(flag) {
    const t = CONFIG.teams[flag.team];
    const where = flag.state === "carried" ? flag.carrierAt : flag.at;
    const text = flag.state === "home" ? `${t.name} flag` : flag.state === "carried" ? `${t.name} flag (carried)` : `${t.name} flag (dropped)`;
    UI.marker(null, `ctf:flag:${flag.team}`, asArray(where), { text, color: t.color, range: 2000 });
}

function smallestTeam() {
    const count = {};
    for (const team of TEAMS) count[team] = Players.inTeam(team).length;
    return TEAMS.reduce((best, team) => (count[team] < count[best] ? team : best), TEAMS[0]);
}

function spawnAtBase(player) {
    const t = CONFIG.teams[Players.getTeam(player)];
    const angle = Math.random() * Math.PI * 2;
    const at = [t.base[0] + Math.cos(angle) * 6, t.base[1], t.base[2] + Math.sin(angle) * 6];
    Players.respawn(player, at, t.heading);
    for (const weapon of CONFIG.loadout) Players.giveWeapon(player, weapon);
}

function join(player) {
    if (!Players.getTeam(player) || !CONFIG.teams[Players.getTeam(player)]) Players.setTeam(player, smallestTeam());
    const team = Players.getTeam(player);
    stat(player);
    spawnAtBase(player);
    UI.timer(player, Math.max(1, Math.round((round.endsAt - Date.now()) / 1000)), { label: "Capture the flag" });
    UI.centerMessage(player, `You are ${teamName(team)}`, {
        subtitle: `Bring the ${teamName(other(team))} flag to your base. Tab: scores.`, duration: 5, color: CONFIG.teams[team].color,
    });
    for (const t of TEAMS) flagMarker(round.flags[t]);
    pushScore();
}

// --- Flags ---

function sendHome(flag, why) {
    const t = CONFIG.teams[flag.team];
    clearTimeout(flag.returnTimer);
    flag.returnTimer = null;
    if (flag.state === "carried") World.detachProp(flag.prop, t.base, t.heading);
    else World.moveProp(flag.prop, t.base, t.heading);
    flag.state = "home";
    flag.carrier = 0;
    flag.at = t.base;
    Zones.remove(flag.zone);
    flag.zone = Zones.sphere(t.base, CONFIG.touchRadius);
    flagMarker(flag);
    if (why) UI.notify(null, why, { color: t.color });
}

function take(flag, player) {
    clearTimeout(flag.returnTimer);
    flag.returnTimer = null;
    if (!World.attachProp(flag.prop, player, CONFIG.carryBone, CONFIG.carryOffset)) return;
    Zones.remove(flag.zone);
    flag.zone = 0;
    flag.state = "carried";
    flag.carrier = idOf(player);
    flag.carrierAt = asArray(Players.getPosition(player) || flag.at);
    flagMarker(flag);
    UI.notify(null, `${nameOf(player)} took the ${teamName(flag.team)} flag`, { color: CONFIG.teams[Players.getTeam(player)].color });
    UI.centerMessage(player, "You have the flag", { subtitle: "Bring it to your base", duration: 3, color: "#ffd75a" });
}

// The carrier died or left: the flag lies where they were (the server puts it down there).
function drop(flag, at) {
    const prop = World.getProp(flag.prop);
    flag.at = prop && !prop.attachedTo ? asArray(prop.position) : asArray(at || flag.carrierAt);
    if (prop && prop.attachedTo) World.detachProp(flag.prop, flag.at, 0);
    flag.state = "dropped";
    flag.carrier = 0;
    flag.zone = Zones.sphere(flag.at, CONFIG.touchRadius);
    flagMarker(flag);
    UI.notify(null, `The ${teamName(flag.team)} flag was dropped`, { color: CONFIG.teams[flag.team].color });
    flag.returnTimer = setTimeout(() => round.running && flag.state === "dropped" && sendHome(flag, `The ${teamName(flag.team)} flag went home`), CONFIG.returnSeconds * 1000);
}

function capture(player, flag) {
    const team = Players.getTeam(player);
    round.captures[team]++;
    stat(player).captures++;
    sendHome(flag, null);
    UI.centerMessage(null, `${teamName(team)} scores`, { subtitle: `${nameOf(player)} captured the ${teamName(flag.team)} flag`, duration: 4, color: CONFIG.teams[team].color });
    pushScore();
    if (round.captures[team] >= CONFIG.capturesToWin) finish(`${teamName(team)} reached ${CONFIG.capturesToWin} captures`);
}

function near(player, at, radius) {
    const p = Players.getPosition(player);
    if (!p) return false;
    const dx = p.x - at[0], dy = p.y - at[1], dz = p.z - at[2];
    return dx * dx + dy * dy + dz * dz <= radius * radius;
}

// Who touches what: from the zones' players (an entry event alone would miss a player already standing
// there when a flag comes back), twice a second.
function check() {
    if (!round.running) return;
    for (const team of TEAMS) {
        const flag = round.flags[team];
        if (flag.state === "carried") {
            const carrier = Players.get(flag.carrier);
            if (!carrier) continue; // left: playerDisconnect drops it
            const at = Players.getPosition(carrier);
            if (at) flag.carrierAt = [at.x, at.y, at.z];
            // Scored: at the carrier's own base while their own flag is home.
            const own = round.flags[other(team)];
            if (own.state === "home" && near(carrier, CONFIG.teams[own.team].base, CONFIG.baseRadius)) capture(carrier, flag);
            continue;
        }
        for (const player of Zones.players(flag.zone)) {
            if (!Players.isAlive(player)) continue;
            const pteam = Players.getTeam(player);
            if (pteam === team) {
                if (flag.state === "dropped") {
                    sendHome(flag, `${nameOf(player)} returned the ${teamName(team)} flag`);
                    break;
                }
            } else if (pteam && !TEAMS.some((t) => round.flags[t].carrier === player.id)) {
                take(flag, player);
                break;
            }
        }
    }
}

function markersTick() {
    if (!round.running) return;
    for (const team of TEAMS) if (round.flags[team].state === "carried") flagMarker(round.flags[team]);
}

// --- Round ---

function start() {
    if (round.running) return "A round is already running.";
    round.running = true;
    round.stats.clear();
    for (const team of TEAMS) {
        round.captures[team] = 0;
        round.flags[team] = newFlag(team);
    }
    round.endsAt = Date.now() + CONFIG.roundSeconds * 1000;
    round.timer = setTimeout(() => finish("Time is up"), CONFIG.roundSeconds * 1000);
    let ticks = 0;
    round.loop = setInterval(() => {
        check();
        if (++ticks % 2 === 0) markersTick();
    }, 500);
    for (const player of Players.all()) Players.setTeam(player, null);
    for (const player of Players.all()) join(player);
    console.log(`[CTF] round started: ${Players.all().length} players`);
    return "Round started.";
}

function finish(reason) {
    if (!round.running) return "No round is running.";
    round.running = false;
    clearTimeout(round.timer);
    clearInterval(round.loop);
    for (const team of TEAMS) {
        const flag = round.flags[team];
        clearTimeout(flag.returnTimer);
        if (flag.zone) Zones.remove(flag.zone);
        World.removeProp(flag.prop);
        UI.removeMarker(null, `ctf:flag:${team}`);
    }
    const [a, b] = TEAMS;
    const winner = round.captures[a] === round.captures[b] ? null : round.captures[a] > round.captures[b] ? a : b;
    pushScore();
    UI.timer(null, null);
    UI.hideText(null, "ctf:score");
    UI.showScoreboard(null, true);
    UI.centerMessage(null, winner ? `${teamName(winner)} wins` : "Draw", {
        subtitle: `${reason}. ${round.captures[a]} - ${round.captures[b]}`, duration: 8, color: winner ? CONFIG.teams[winner].color : "#ffd75a",
    });
    setTimeout(() => UI.showScoreboard(null, false), 8000);
    for (const player of Players.all()) Players.setTeam(player, null);
    console.log(`[CTF] round over (${reason}): ${winner ? teamName(winner) : "draw"}`);
    return "Round ended.";
}

function command(player, args) {
    const word = (args[0] || "").toLowerCase();
    if (word === "start" || word === "stop") {
        if (player && !Security.isAdmin(player.accountId)) return "Only admins can start or stop a round.";
        return word === "start" ? start() : finish("Stopped by an admin");
    }
    if (!round.running) return "No round is running. An admin starts one with /ctf start.";
    const left = Math.max(0, Math.round((round.endsAt - Date.now()) / 1000));
    return `${TEAMS.map((t) => `${teamName(t)} ${round.captures[t]}`).join(" - ")}, ${left} s left`;
}

// "/ctf ..." from the client script (client/main.js), and "ctf ..." typed in the server console.
Events.onClient("ctf:command", (player, payload) => {
    const data = typeof payload === "string" ? JSON.parse(payload || "{}") : payload || {};
    const args = Array.isArray(data.args) ? data.args.map(String).slice(0, 4) : [];
    Chat.sendToPlayer(player, command(player, args));
});
Events.on("consoleCommand", (cmd, args) => {
    if (cmd === "ctf") console.log(`[CTF] ${command(null, args || [])}`);
});

// Players who arrive during a round join the smaller team.
Events.on("playerReady", (player) => {
    if (round.running) setTimeout(() => round.running && Players.get(player) && join(player), 2000);
});

Events.on("playerDeath", (victim, killer) => {
    if (!round.running) return;
    stat(victim).deaths++;
    if (killer && killer.id !== victim.id) {
        stat(killer).kills++;
        UI.notify(null, `${nameOf(killer)} killed ${nameOf(victim)}`, { color: "#ffb08a" });
    }
    for (const team of TEAMS) {
        const flag = round.flags[team];
        if (flag.state === "carried" && flag.carrier === victim.id) drop(flag, Players.getPosition(victim));
    }
    pushScore();
    UI.centerMessage(victim, "You died", { subtitle: `Back in ${CONFIG.respawnSeconds} s`, duration: CONFIG.respawnSeconds, color: "#ff6a5a" });
    setTimeout(() => round.running && Players.get(victim) && spawnAtBase(victim), CONFIG.respawnSeconds * 1000);
});

Events.on("playerDisconnect", (player) => {
    if (!round.running) return;
    for (const team of TEAMS) {
        const flag = round.flags[team];
        if (flag.state === "carried" && flag.carrier === player.id) drop(flag, flag.carrierAt);
    }
    pushScore();
});

Events.on("resourceStop", (name) => {
    if (name === "ctf" && round.running) finish("The gamemode stopped");
});

console.log("[CTF] capture the flag loaded: /ctf start (admins) or \"ctf start\" in the server console");
