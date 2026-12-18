// Roleplay example - server script.
// One character per account (player.accountId), kept in roleplay.db (node:sqlite):
//   first join -> the client opens the creator (rp:openCreator)
//   rp:save    -> checked here, saved, worn by the client (rp:saved) and shown in the nametag
//   later      -> worn on join (rp:apply); "/character" in the chat reopens the creator (rp:edit)
//   rp:colors  -> every client: the custom colours of everyone online, on their carrier items
//   rp:paint   <- a player's own warpaint (PNG masks, painted on the paint page), kept with the character
//   rp:paints  -> every client: {carrier item: {part, hash}}; rp:paintGet/rp:paintData fetch a mask once

const { DatabaseSync } = process.getBuiltinModule("node:sqlite");
const { createHash } = process.getBuiltinModule("node:crypto");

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
        if (![h.top, h.mask, h.hair, h.head].every((p) => p === undefined || isPart(p))) return { error: "Unknown clothes." };
        // A top fits the skin layer of its own build only (another build's: no hands, or no torso).
        const torso = /^\d{2}$/.test(h.torso) ? h.torso : "01";
        const topBuild = (/^g_rst_upperbody_(\d+)[a-z]/.exec(h.top || "") || [])[1];
        if (h.top && topBuild && topBuild !== torso) return { error: "That top does not fit this build." };
        human = {
            tone: TONES.includes(h.tone) ? h.tone : "cau",
            torso: /^\d{2}$/.test(h.torso) ? h.torso : "01",
            top: h.top || "",
            bottom: h.bottom,
            mask: h.mask || "",
            hair: h.hair || "",
            head: h.head || "",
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
const COLOR_SLOTS = ["17", "19", "21", "24"]; // eyes, hair, skin, warpaint colour (set from the paint page)
// Warpaint of a player's own: a mask lives on a paint item type, so it rides on a carrier too.
const PAINT_SLOTS = { 22: "head", 23: "body" }; // face paint item, body paint item
const range = (prefix, n) => Array.from({ length: n }, (_, i) => `${prefix}${String(i + 1).padStart(3, "0")}`);
const CARRIERS = {
    17: range("item_customization_player_eye_color_", 10),
    19: range("item_customization_player_hair_color_", 8)
        .concat(["rnf", "tmp", "vlt"].flatMap((r) => range("item_customization_player_hair_color_", 19).map((n) => `${n}_${r}`))),
    21: range("item_customization_player_skin_color_", 8),
    22: range("item_customization_player_warpaint_face_", 22)
        .concat(["mtx_pack002", "mtx_pack012", "mtx_pack030", "mtx_pack032", "mtx_pack034", "secops", "trailer", "zeswanomad"].map((n) => `item_customization_player_warpaint_face_${n}`)),
    24: range("item_customization_player_warpaint_color_", 24)
        .concat(["mtx_pack002", "mtx_pack012", "mtx_pack030", "mtx_pack032", "mtx_pack034", "secops", "trailer", "zeswanomad"].map((n) => `item_customization_player_warpaint_color_${n}`)),
    23: range("item_customization_player_warpaint_body_", 40)
        .concat(["mtx_pack002", "mtx_pack012", "mtx_pack030", "mtx_pack032", "mtx_pack034", "secops", "zeswanomad"].map((n) => `item_customization_player_warpaint_body_${n}`)),
};
// Does this character want a carrier in that slot (a custom colour, or a painted mask)?
function wantsCarrier(character, slot) {
    const navi = character.navi || {};
    if (character.species !== "navi") return false;
    return slot in PAINT_SLOTS ? !!(navi.paint || {})[PAINT_SLOTS[slot]] : !!(navi.colors || {})[slot];
}
const online = new Map(); // key -> {player, character}
const carriersOf = new Map(); // key -> {slot: carrier item}
const keyOf = (player) => player.accountId || `id:${player.id}`;

// Carriers for everyone online: kept when still free, else the first item no other player wears.
function assignCarriers() {
    const next = new Map();
    for (const slot of COLOR_SLOTS.concat(Object.keys(PAINT_SLOTS))) {
        const taken = new Set();
        // Items players wear as they are (nothing of their own there) stay theirs.
        for (const { character } of online.values()) {
            const navi = character.navi || {};
            if (character.species === "navi" && !wantsCarrier(character, slot) && navi.chosen && navi.chosen[slot]) taken.add(navi.chosen[slot]);
        }
        const wanting = [...online.entries()].filter(([, { character }]) => wantsCarrier(character, slot));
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
        for (const [slot, item] of Object.entries(carriers)) {
            if (COLOR_SLOTS.includes(slot)) items[item] = entry.character.navi.colors[slot];
        }
    }
    return items;
}

// {carrier item: {part, hash}}: the masks themselves are fetched by hash (rp:paintGet), once per client.
const masks = new Map(); // hash -> PNG base64
const hashOf = (png) => createHash("sha1").update(png).digest("hex");
function paintTable() {
    const items = {};
    masks.clear();
    for (const [key, carriers] of carriersOf) {
        const entry = online.get(key);
        if (!entry) continue;
        for (const [slot, item] of Object.entries(carriers)) {
            const part = PAINT_SLOTS[slot];
            const png = part && ((entry.character.navi || {}).paint || {})[part];
            if (!png) continue;
            const hash = hashOf(png);
            masks.set(hash, png);
            items[item] = { part, hash };
        }
    }
    return items;
}

// A mask as a client sent it: PNG in base64, at most 1.5 MB (the client decodes and checks its size).
const MAX_MASK = 2000000;
const isMask = (v) => typeof v === "string" && v.length <= MAX_MASK && v.startsWith("iVBORw0KGgo") && /^[A-Za-z0-9+/=]+$/.test(v);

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
    const paints = paintTable();
    for (const { player } of online.values()) {
        send(player, "rp:colors", { items: table });
        send(player, "rp:paints", { items: paints });
    }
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
    const before = load(account);
    if (character.species === "navi" && before && before.navi && before.navi.paint) character.navi.paint = before.navi.paint;
    // The warpaint colour is the paint page's, which the creator does not show.
    if (character.species === "navi" && before && before.navi && (before.navi.colors || {})["24"]) character.navi.colors["24"] = before.navi.colors["24"];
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

// A player's own warpaint: {head, body}, each a PNG mask (base64) or null to wear the game's.
const updateNavi = db.prepare("UPDATE characters SET navi = ?, updated = ? WHERE account = ?");
Events.onClient("rp:paint", (player, payload) => {
    const account = player.accountId;
    const character = load(account);
    let paint;
    try {
        paint = typeof payload === "string" ? JSON.parse(payload) : payload;
    } catch {
        return;
    }
    if (!character || character.species !== "navi" || !paint || typeof paint !== "object") {
        send(player, "rp:paintSaved", { ok: false, text: "A Na'vi character first." });
        return;
    }
    const next = Object.assign({}, character.navi.paint || {});
    for (const part of ["head", "body"]) {
        if (!(part in paint)) continue;
        if (paint[part] === null) delete next[part];
        else if (isMask(paint[part])) next[part] = paint[part];
        else {
            send(player, "rp:paintSaved", { ok: false, text: `The ${part} mask is not a PNG (or over 1.5 MB).` });
            return;
        }
    }
    character.navi.paint = next;
    // The paint's colour: four [r, g, b] for the slot 24 item (one carrier of ours, as the other colours).
    if ("colors" in paint) {
        const colors = Object.assign({}, character.navi.colors || {});
        const checked = checkColors({ 24: paint.colors });
        if (checked["24"]) colors["24"] = checked["24"];
        else delete colors["24"];
        character.navi.colors = colors;
    }
    updateNavi.run(JSON.stringify(character.navi), Date.now(), account);
    online.set(keyOf(player), { player, character });
    console.log(`[ROLEPLAY] ${account} painted: ${Object.keys(next).join(", ") || "none"}`);
    send(player, "rp:paintSaved", { ok: true });
    shareColors([keyOf(player)]);
});
Events.onClient("rp:paintMine", (player) => {
    const character = load(player.accountId);
    const navi = (character && character.navi) || {};
    send(player, "rp:paintMine", Object.assign({}, navi.paint || {}, { colors: (navi.colors || {})["24"] || null }));
});
Events.onClient("rp:paintGet", (player, payload) => {
    let hash;
    try {
        hash = (typeof payload === "string" ? JSON.parse(payload) : payload).hash;
    } catch {
        return;
    }
    if (typeof hash === "string" && masks.has(hash)) send(player, "rp:paintData", { hash, png: masks.get(hash) });
});

Events.on("playerDisconnect", (player) => {
    console.log(`[ROLEPLAY] ${player.accountId || "?"} left`);
    if (online.delete(keyOf(player))) shareColors();
});

console.log("[ROLEPLAY] server started");
