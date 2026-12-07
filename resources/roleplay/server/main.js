// Roleplay example - server script.
// One character per account (player.accountId), kept in roleplay.db (node:sqlite):
//   first join -> the client opens the creator (rp:openCreator)
//   rp:save    -> checked here, saved, worn by the client (rp:saved) and shown in the nametag
//   later      -> worn on join (rp:apply); "/character" in the chat reopens the creator (rp:edit)
//   rp:colors  -> every client: the custom colours of everyone online, on their carrier items

const { DatabaseSync } = process.getBuiltinModule("node:sqlite");

const db = new DatabaseSync("roleplay.db");
db.exec(`CREATE TABLE IF NOT EXISTS characters (
    account   TEXT PRIMARY KEY,
    first     TEXT NOT NULL,
    last      TEXT NOT NULL,
    age       INTEGER NOT NULL,
    clan      TEXT NOT NULL DEFAULT '',
    species   TEXT NOT NULL,
    navi      TEXT NOT NULL DEFAULT '{}',
    human     TEXT NOT NULL DEFAULT '{}',
    updated   INTEGER NOT NULL
)`);
const selectCharacter = db.prepare("SELECT * FROM characters WHERE account = ?");
const upsertCharacter = db.prepare(`INSERT INTO characters (account, first, last, age, clan, species, navi, human, updated)
    VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
    ON CONFLICT(account) DO UPDATE SET first = excluded.first, last = excluded.last, age = excluded.age, clan = excluded.clan,
        species = excluded.species, navi = excluded.navi, human = excluded.human, updated = excluded.updated`);

const CLANS = ["sarentu", "aranahe", "zeswa", "other"];
const TONES = ["cau", "eas", "mid", "his", "sas", "afr"];

function load(account) {
    const row = account ? selectCharacter.get(account) : undefined;
    if (!row) return null;
    return {
        species: row.species,
        identity: { first: row.first, last: row.last, age: row.age, clan: row.clan },
        navi: JSON.parse(row.navi),
        human: JSON.parse(row.human),
    };
}

// 2..20 letters, spaces, ' and - (the creator page checks the same).
function nameError(value) {
    if (typeof value !== "string") return "Required.";
    const v = value.trim();
    if (!v) return "Required.";
    if (!/^[\p{L} '\-]+$/u.test(v)) return "Letters, spaces, ' and - only.";
    const letters = [...v.replace(/[ '\-]/g, "")].length;
    if (letters < 2) return "At least 2 letters.";
    if (letters > 20) return "At most 20 letters.";
    return "";
}

const isPart = (v) => typeof v === "string" && v.length <= 96 && /^[\w.]*$/.test(v);

// What a client sent, checked field by field: the payload is untrusted. Returns {character} or {error}.
function check(state) {
    if (!state || typeof state !== "object") return { error: "Nothing to save." };
    const species = state.species === "human" ? "human" : state.species === "navi" ? "navi" : null;
    if (!species) return { error: "Pick a species." };
    const id = state.identity || {};
    const err = nameError(id.first) || nameError(id.last);
    if (err) return { error: `Name: ${err}` };
    const age = Number(id.age);
    if (!Number.isInteger(age) || age < 18 || age > 99) return { error: "Age: 18 to 99." };
    const clan = species === "navi" ? String(id.clan || "") : "";
    if (species === "navi" && !CLANS.includes(clan)) return { error: "Pick your clan." };
    const identity = { first: id.first.trim(), last: id.last.trim(), age, clan };

    let navi = {};
    if (species === "navi") {
        const n = state.navi || {};
        const face = Array.isArray(n.face) ? n.face.slice(0, 18).map((f) => (typeof f === "number" && f >= 0 && f <= 1 ? f : 0.5)) : [];
        const chosen = {};
        for (const [slot, item] of Object.entries(n.chosen || {})) {
            if (/^\d{1,5}$/.test(slot) && isPart(item)) chosen[slot] = item;
        }
        navi = { male: n.male ? 1 : 0, face, chosen, colors: checkColors(state.colors) };
    }
    let human = {};
    if (species === "human") {
        const h = state.human || {};
        if (!isPart(h.bottom) || !h.bottom) return { error: "Pick trousers first." };
        if (![h.top, h.mask, h.hair].every((p) => p === undefined || isPart(p))) return { error: "Unknown clothes." };
        // A top fits the skin layer of its own build only (another build's: no hands, or no torso).
        const torso = /^\d{2}$/.test(h.torso) ? h.torso : "01";
        const topBuild = (/^g_rst_upperbody_(\d+)[a-z]/.exec(h.top || "") || [])[1];
        if (h.top && topBuild !== torso) return { error: "That top does not fit this build." };
        human = {
            tone: TONES.includes(h.tone) ? h.tone : "cau",
            torso: /^\d{2}$/.test(h.torso) ? h.torso : "01",
            top: h.top || "",
            bottom: h.bottom,
            mask: h.mask || "",
            hair: h.hair || "",
        };
    }
    return { character: { species, identity, navi, human } };
}

// Custom colours: {slot: four [r, g, b]} for the colour slots (linear values the game uses, 0..4).
function checkColors(colors) {
    const out = {};
    if (!colors || typeof colors !== "object") return out;
    for (const slot of COLOR_SLOTS) {
        const c = colors[slot];
        if (!Array.isArray(c) || c.length !== 4) continue;
        const ok = c.every((rgb) => Array.isArray(rgb) && rgb.length === 3 && rgb.every((v) => typeof v === "number" && v >= 0 && v <= 4));
        if (ok) out[slot] = c.map((rgb) => rgb.map((v) => Math.round(v * 10000) / 10000));
    }
    return out;
}

// --- Custom colours in multiplayer ---
// A colour lives on an item type, the same for every character wearing that item. So each player with
// custom colours wears a "carrier" in that slot that no other player here wears, and every client gets
// the table {carrier item: colours} (rp:colors) and writes it on its own game (Character.setItemColors).
const COLOR_SLOTS = ["17", "19", "21"]; // eyes, hair, skin
const range = (prefix, n) => Array.from({ length: n }, (_, i) => `${prefix}${String(i + 1).padStart(3, "0")}`);
const CARRIERS = {
    17: range("item_customization_player_eye_color_", 10),
    19: range("item_customization_player_hair_color_", 8)
        .concat(["rnf", "tmp", "vlt"].flatMap((r) => range("item_customization_player_hair_color_", 19).map((n) => `${n}_${r}`))),
    21: range("item_customization_player_skin_color_", 8),
};
const online = new Map(); // key -> {player, character}
const carriersOf = new Map(); // key -> {slot: carrier item}
const keyOf = (player) => player.accountId || `id:${player.id}`;

// Carriers for everyone online: kept when still free, else the first item no other player wears.
function assignCarriers() {
    const next = new Map();
    for (const slot of COLOR_SLOTS) {
        const taken = new Set();
        // Items players wear as they are (no custom colour there) stay theirs.
        for (const { character } of online.values()) {
            const navi = character.navi || {};
            if (character.species === "navi" && !(navi.colors || {})[slot] && navi.chosen && navi.chosen[slot]) taken.add(navi.chosen[slot]);
        }
        const wanting = [...online.entries()].filter(([, { character }]) => character.species === "navi" && ((character.navi || {}).colors || {})[slot]);
        // Previous carriers first, so a player keeps theirs.
        const order = wanting.sort(([a], [b]) => (carriersOf.get(a) || {})[slot] ? -1 : (carriersOf.get(b) || {})[slot] ? 1 : 0);
        for (const [key] of order) {
            const before = (carriersOf.get(key) || {})[slot];
            let item = before && !taken.has(before) ? before : CARRIERS[slot].find((c) => !taken.has(c));
            if (!item) continue; // more players than carriers: this one shows the colour of its own pick
            taken.add(item);
            if (!next.has(key)) next.set(key, {});
            next.get(key)[slot] = item;
        }
    }
    const changed = [];
    for (const key of online.keys()) {
        if (JSON.stringify(next.get(key) || {}) !== JSON.stringify(carriersOf.get(key) || {})) changed.push(key);
    }
    carriersOf.clear();
    for (const [key, value] of next) carriersOf.set(key, value);
    return changed;
}

function colorTable() {
    const items = {};
    for (const [key, carriers] of carriersOf) {
        const entry = online.get(key);
        if (!entry) continue;
        for (const [slot, item] of Object.entries(carriers)) items[item] = entry.character.navi.colors[slot];
    }
    return items;
}

// The character as worn: its carriers in the place of its picks.
function worn(key, character) {
    const carriers = carriersOf.get(key);
    if (!carriers || character.species !== "navi") return character;
    return Object.assign({}, character, { navi: Object.assign({}, character.navi, { chosen: Object.assign({}, character.navi.chosen, carriers) }) });
}

// Everyone gets the table; players whose carriers changed wear their look again.
function shareColors(alsoApply) {
    const changed = assignCarriers();
    const table = colorTable();
    for (const { player } of online.values()) send(player, "rp:colors", { items: table });
    for (const key of new Set(changed.concat(alsoApply || []))) {
        const entry = online.get(key);
        if (entry) send(entry.player, "rp:apply", worn(key, entry.character));
    }
}

function fullName(character) {
    return `${character.identity.first} ${character.identity.last}`;
}

function send(player, event, data) {
    player.emit(event, JSON.stringify(data));
}

// The client script asks once it runs (on join, and after a reload of this resource): wear the
// saved character, or make one. (The client waits until it is in the world to act on it.)
function greet(player) {
    const character = load(player.accountId);
    if (character) {
        console.log(`[ROLEPLAY] ${player.accountId} is ${fullName(character)}`);
        player.setNametagText(fullName(character));
        online.set(keyOf(player), { player, character });
        shareColors([keyOf(player)]);
    } else {
        console.log(`[ROLEPLAY] ${player.accountId} has no character yet: opening the creator`);
        send(player, "rp:openCreator", { firstJoin: true });
    }
}
Events.onClient("rp:hello", (player) => greet(player));
Events.on("playerReady", (player) => greet(player)); // as well: the client may ask before it can

Events.onClient("rp:edit", (player) => {
    send(player, "rp:openCreator", { firstJoin: false, character: load(player.accountId) });
});

Events.onClient("rp:save", (player, state) => {
    const account = player.accountId;
    if (!account) return;
    const { character, error } = check(state);
    if (error) {
        send(player, "rp:saved", { ok: false, text: error });
        return;
    }
    const { identity } = character;
    upsertCharacter.run(account, identity.first, identity.last, identity.age, identity.clan, character.species,
        JSON.stringify(character.navi), JSON.stringify(character.human), Date.now());
    player.setNametagText(fullName(character));
    console.log(`[ROLEPLAY] ${account} saved ${fullName(character)} (${character.species})`);
    online.set(keyOf(player), { player, character });
    assignCarriers();
    send(player, "rp:saved", { ok: true, text: "Saved: welcome to Pandora.", character: worn(keyOf(player), character) });
    shareColors();
});

Events.on("playerDisconnect", (player) => {
    console.log(`[ROLEPLAY] ${player.accountId || "?"} left`);
    if (online.delete(keyOf(player))) shareColors();
});

console.log("[ROLEPLAY] server started");
