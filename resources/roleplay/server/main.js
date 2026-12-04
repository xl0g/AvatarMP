// Roleplay example - server script.
// One character per account (player.accountId), kept in roleplay.db (node:sqlite):
//   first join -> the client opens the creator (rp:openCreator)
//   rp:save    -> checked here, saved, worn by the client (rp:saved) and shown in the nametag
//   later      -> worn on join (rp:apply); "/character" in the chat reopens the creator (rp:edit)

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
        navi = { male: n.male ? 1 : 0, face, chosen };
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
        send(player, "rp:apply", character);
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
    send(player, "rp:saved", { ok: true, text: "Saved: welcome to Pandora.", character });
});

Events.on("playerDisconnect", (player) => {
    console.log(`[ROLEPLAY] ${player.accountId || "?"} left`);
});

console.log("[ROLEPLAY] server started");
