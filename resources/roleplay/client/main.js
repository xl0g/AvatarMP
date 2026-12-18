// Roleplay example - client script.
// The server decides who you are (rp:apply) and when to make a character (rp:openCreator);
// this script shows the creator page and wears looks through the game natives:
//   Character.isReady/getCatalog/getLook/setLook, Human.getParts/play/stop/isPlaying.

const CREATOR_URL = "fw://resources/roleplay/client/creator.html";

let view = -1;
let opening = null;    // what the server sent with rp:openCreator
let wornBefore = null;   // the Na'vi look to go back to when the creator closes unsaved
let humanBefore = "";    // the human's parts worn when it opened ("" for the Na'vi)
let naviPreviewed = false; // a Na'vi preview changed the look since

// Ready: in the world, and the game's item catalog read (the game reads it up to 2 s after we are in
// the world; a look worn before it named no item and left the character bare).
function catalogLoaded() {
    const catalog = Character.getCatalog();
    return !!catalog && (Array.isArray(catalog) ? catalog.length > 0 : Object.keys(catalog).length > 0);
}
const ready = () => Character.isReady() && catalogLoaded();
function whenReady(fn) {
    if (ready()) {
        fn();
        return;
    }
    const timer = setInterval(() => {
        if (ready()) {
            clearInterval(timer);
            fn();
        }
    }, 500);
}

// A top fits the skin layer of its own build only ("g_rst_upperbody_02a" on build 02): another build's
// top left the human without hands or torso. A saved look from before that rule gets a top that fits.
// RDA uniform tops go over build 01's skin, as the game's soldiers wear them; a named character's whole
// outfit (cus_*_gear) is worn alone, its own body and legs.
const topBuild = (name) => (/^g_rst_upperbody_(\d+)[a-z]/.exec(name || "") || [])[1] || "";
const isUniform = (name) => /tro_upperbody_/.test(name || "");
const isOutfit = (name) => /^(res_)?cus_\d+_(gear|body)$/.test(name || "");
function humanParts(h) {
    let torso = h.torso || "01";
    let top = h.top || "";
    if (top && topBuild(top) && topBuild(top) !== torso) {
        top = (Human.getParts().top || []).find((t) => topBuild(t) === torso) || "";
    }
    if (isUniform(top)) torso = "01";
    const parts = [];
    if (h.mask) parts.push(h.mask);
    if (!isOutfit(top)) {
        parts.push(h.bottom);
        parts.push(`g_rst_upperbody_${torso}_${h.tone || "cau"}_m`);
    }
    if (top) parts.push(top);
    if (h.head) parts.push(h.head);
    if (h.hair) parts.push(h.hair);
    return parts;
}

// Human.play with new clothes makes a new human (about 2.5 s before it shows); with the clothes it
// already has, or Human.stop, it is instant (the human is kept hidden while we are the Na'vi). New
// clothes one at a time, and only the latest choice: several at once piled up in the game.
const HUMAN_NEW_MS = 2600;
let humanWorn = "";   // what is shown: the human's parts, or "" for the Na'vi
let humanBuilt = "";  // the parts of the human kept for us
let humanWanted = null; // the parts to show next, null when nothing waits
let humanBusyUntil = 0;
let humanTimer = 0;
function pumpHuman() {
    humanTimer = 0;
    if (humanWanted === null) return;
    const parts = humanWanted;
    const key = parts.join(",");
    const isNew = parts.length > 0 && key !== humanBuilt;
    const wait = humanBusyUntil - Date.now();
    if (isNew && wait > 0) {
        humanTimer = setTimeout(pumpHuman, wait);
        return;
    }
    humanWanted = null;
    if (key === humanWorn) return;
    humanWorn = key;
    if (!parts.length) {
        Human.stop();
        return;
    }
    if (isNew) {
        humanBuilt = key;
        humanBusyUntil = Date.now() + HUMAN_NEW_MS;
    }
    Human.play(parts);
}
function playHuman(parts) {
    humanWanted = parts;
    clearTimeout(humanTimer);
    pumpHuman();
}
function stopHuman() {
    playHuman([]);
}

// Wears a saved character: {species, navi: {male, face, chosen}, human: {tone, torso, top, bottom, mask, hair, head}}.
function wear(character) {
    if (character.species === "human" && character.human && character.human.bottom) {
        playHuman(humanParts(character.human));
        return;
    }
    stopHuman();
    if (character.navi) Character.setLook(character.navi, true);
}

// --- Custom colours (server: rp:colors) ---
// The table {item: four [r, g, b]} of everyone's carriers, written on this game; items dropped from it get
// the game's colours back. The creator previews colours on our own picks (previewed), put back on close.
let colorTable = {};     // as the server last sent it
let appliedColors = {};  // item -> JSON of what we wrote
const previewed = new Set();
const previewTimers = {};
const pendingColors = {};
function flushColors(item) {
    previewTimers[item] = 0;
    if (!(item in pendingColors)) return;
    const colors = pendingColors[item];
    delete pendingColors[item];
    Character.setItemColors(item, colors);
    previewTimers[item] = setTimeout(() => flushColors(item), 50);
}
function applyColorTable() {
    let missing = false;
    for (const [item, colors] of Object.entries(colorTable)) {
        const key = JSON.stringify(colors);
        if (appliedColors[item] === key) continue;
        if (Character.setItemColors(item, colors)) appliedColors[item] = key;
        else missing = true; // the catalog not read yet
    }
    for (const item of Object.keys(appliedColors)) {
        if (!(item in colorTable)) {
            Character.setItemColors(item, null);
            delete appliedColors[item];
        }
    }
    if (missing) setTimeout(applyColorTable, 2000);
}
// The previews undone: each previewed item back to the table's colours or the game's.
function endColorPreview() {
    for (const item of previewed) {
        clearTimeout(previewTimers[item]);
        previewTimers[item] = 0;
        delete pendingColors[item];
        if (item in colorTable) {
            Character.setItemColors(item, colorTable[item]);
            appliedColors[item] = JSON.stringify(colorTable[item]);
        } else {
            Character.setItemColors(item, null);
        }
    }
    previewed.clear();
}
Events.on("rp:colors", (payload) => {
    try {
        colorTable = (parsed(payload) || {}).items || {};
    } catch (e) {
        console.log(`[ROLEPLAY] bad colours: ${e}`);
        return;
    }
    whenReady(applyColorTable);
});

// --- Warpaint (server: rp:paints) ---
// The table {carrier item: {part, hash}}; each mask fetched once (rp:paintGet -> rp:paintData) and drawn on that
// item here (Native.call "paint.set", game/script_calls.h). Items dropped from it get the game's mask back.
let paintTable = {};
const paintCache = {};   // hash -> PNG base64
const appliedPaint = {}; // item -> hash written
const askedPaint = new Set();
const hasNative = () => typeof Native !== "undefined";
function setPaint(item, part, png, live = false) {
    const out = Native.call("paint.set", JSON.stringify({ item, part, png, live }));
    if (out !== "ok") console.log(`[ROLEPLAY] paint ${item} ${part}: ${out}`);
    return out === "ok";
}
function applyPaintTable() {
    if (!hasNative()) return;
    for (const [item, { part, hash }] of Object.entries(paintTable)) {
        if (appliedPaint[item] === hash) continue;
        if (!(hash in paintCache)) {
            if (!askedPaint.has(hash)) {
                askedPaint.add(hash);
                Events.emitServer("rp:paintGet", { hash });
            }
            continue;
        }
        if (setPaint(item, part, paintCache[hash])) appliedPaint[item] = hash;
    }
    for (const item of Object.keys(appliedPaint)) {
        if (!(item in paintTable)) {
            setPaint(item, "head", null);
            setPaint(item, "body", null);
            delete appliedPaint[item];
        }
    }
}
Events.on("rp:paints", (payload) => {
    try {
        paintTable = (parsed(payload) || {}).items || {};
    } catch (e) {
        console.log(`[ROLEPLAY] bad paint table: ${e}`);
        return;
    }
    whenReady(applyPaintTable);
});
Events.on("rp:paintData", (payload) => {
    try {
        const { hash, png } = parsed(payload);
        paintCache[hash] = png;
        askedPaint.delete(hash);
    } catch (e) {
        console.log(`[ROLEPLAY] bad paint data: ${e}`);
        return;
    }
    whenReady(applyPaintTable);
});

// Page events (callEvent) arrive parsed; accept JSON text too.
const parsed = (payload) => (typeof payload === "string" ? JSON.parse(payload) : payload);

// The creator's camera between two framings, by species (a Na'vi stands about 2.7 m, a human 1.8 m):
// zoom 0 the whole body, 1 the face. Orbit turns the view around the character.
const FRAMING = {
    navi: { body: { distance: 4.2, height: 1.7, look: 1.45, side: 1.4 }, face: { distance: 1.1, height: 2.5, look: 2.45, side: 0.35 } },
    human: { body: { distance: 3.2, height: 1.2, look: 1.0, side: 1.05 }, face: { distance: 0.9, height: 1.65, look: 1.62, side: 0.28 } },
};
function frame({ zoom = 0, orbit = 0, species = "navi" }) {
    const f = FRAMING[species === "human" ? "human" : "navi"];
    const t = Math.max(0, Math.min(1, Number(zoom) || 0));
    const mix = (k) => f.body[k] + (f.face[k] - f.body[k]) * t;
    Camera.portrait(true, { distance: mix("distance"), height: mix("height"), look: mix("look"), side: mix("side"), orbit: Number(orbit) || 0 });
}

function closeCreator() {
    endColorPreview();
    Camera.portrait(false);
    if (view >= 0) {
        Web.destroyView(view);
        view = -1;
    }
}

function openCreator(data) {
    opening = data || {};
    if (view >= 0) {
        Web.focusView(view);
        return;
    }
    wornBefore = Character.getLook();
    humanBefore = humanWorn;
    naviPreviewed = false;
    view = Web.createView(CREATOR_URL, { focus: true, visible: true });
    console.log(`[ROLEPLAY] creator opened (view ${view})`);

    // A page that never answers (the web UI down): no creator, the game's camera back.
    let answered = false;
    const opened = view;
    setTimeout(() => {
        if (!answered && view === opened) {
            console.log("[ROLEPLAY] the creator page did not answer in 10 s: closed");
            closeCreator();
        }
    }, 10000);

    Web.on(view, "ready", () => {
        answered = true;
        // Facing the character, who stands right of the panel: once the page is up.
        frame({ zoom: 0, orbit: 0, species: (opening.character && opening.character.species) || (humanWorn ? "human" : "navi") });
        const saved = opening.character || {};
        const savedNavi = saved.navi && saved.navi.chosen && Object.keys(saved.navi.chosen).length ? saved.navi : null;
        const look = Character.getLook();
        const parts = Human.getParts();
        Web.emit(view, "rp:data", {
            nickname: opening.nickname || "",
            firstJoin: !!opening.firstJoin,
            species: saved.species || (Human.isPlaying() ? "human" : "navi"),
            identity: saved.identity || null,
            colors: (saved.navi && saved.navi.colors) || {},
            navi: {
                // A saved human keeps an empty Na'vi part ({}): the look worn then, not an empty one.
                male: savedNavi ? savedNavi.male : look.male,
                face: savedNavi ? savedNavi.face : look.face,
                chosen: savedNavi ? savedNavi.chosen : look.chosen,
                groups: Character.getCatalog(),
            },
            human: Object.assign({}, parts, { chosen: saved.human || {} }),
        });
    });

    // Previews: worn here only, not sent to anyone. The page sends a Na'vi look only when it changed
    // (wearing one again re-dresses the character, about a second); the species on its own.
    const safely = (what, payload, fn) => {
        try {
            fn(parsed(payload));
        } catch (e) {
            console.log(`[ROLEPLAY] bad ${what}: ${e}`);
        }
    };
    // (A plain string arrives decoded: "navi", not JSON text.)
    Web.on(view, "species", (species) => {
        if (species === "navi" || species === '"navi"') stopHuman();
    });
    Web.on(view, "navi", (payload) => safely("navi preview", payload, (look) => {
        stopHuman();
        naviPreviewed = true;
        Character.setLook(look, false);
    }));
    Web.on(view, "human", (payload) => safely("human preview", payload, (look) => {
        if (look.bottom) playHuman(humanParts(look));
    }));

    // Custom colours: the game's colours of an item, for the page's pickers; previews of new ones.
    Web.on(view, "colorsOf", (payload) => safely("colour query", payload, ({ slot, item }) => {
        Web.emit(view, "rp:itemColors", { slot, item, info: Character.getItemColors(String(item)) });
    }));
    Web.on(view, "colors", (payload) => safely("colour preview", payload, ({ item, colors }) => {
        item = String(item);
        previewed.add(item);
        // Written at once, then at most every 50 ms while a picker is dragged (the latest colours last).
        pendingColors[item] = colors || (item in colorTable ? colorTable[item] : null);
        if (!previewTimers[item]) flushColors(item);
    }));

    Web.on(view, "camera", (payload) => {
        try {
            frame(parsed(payload));
        } catch (e) {
            console.log(`[ROLEPLAY] bad camera: ${e}`);
        }
    });

    Web.on(view, "close", () => {
        // Back to what was worn: the same body; the Na'vi look only if a preview changed it (wearing a
        // look again re-dresses the character, about a second).
        if (humanBefore) playHuman(humanBefore.split(","));
        else stopHuman();
        if (naviPreviewed && wornBefore && wornBefore.known) Character.setLook(wornBefore, false);
        closeCreator();
    });

    // The server checks and keeps it, then answers rp:saved.
    Web.on(view, "save", (json) => {
        try {
            Events.emitServer("rp:save", parsed(json));
        } catch (e) {
            console.log(`[ROLEPLAY] bad save: ${e}`);
        }
    });
}

// Roleplay: none of the game's own HUD. The whole HUD leaves tutorial tooltips and discovery
// popups up: those are pieces of their own.
const HIDDEN_PIECES = ["Tutorials", "NearbyDiscoveries", "QuestTracker"];
// From the start (the spawn's popups come before any page can show), and again for a while: the
// game builds its HUD settings as it loads.
function hideHud() {
    Hud.setVisible(false);
    return HIDDEN_PIECES.every((piece) => Hud.setPiece(piece, false));
}
hideHud();
let hudTries = 0;
const hudTimer = setInterval(() => {
    hideHud();
    if (++hudTries >= 30) clearInterval(hudTimer);
}, 1000);

// A camera left in portrait by an earlier run of this script (a reload) goes back.
Camera.portrait(false);

Events.on("rp:openCreator", (data) => {
    answeredByServer = true;
    whenReady(() => openCreator(data));
});

Events.on("rp:apply", (character) => {
    answeredByServer = true;
    whenReady(() => wear(character));
});

Events.on("rp:saved", (result) => {
    if (view >= 0) Web.emit(view, "rp:saved", { ok: !!result.ok, text: result.text || "" });
    if (result.ok) {
        wear(result.character);
        closeCreator();
    }
});

// "/character" in the chat: ask the server to reopen the creator.
Events.on("chatSend", (text) => {
    if (typeof text === "string" && text.trim() === "/character") {
        Events.emitServer("rp:edit", {});
        return false;
    }
});

// --- The paint page ("/paint"): draw your own warpaint on a 3D model of your character ---
// The page gets the game's meshes as this game reads them (Native.call "paint.model"), the paint colours
// worn, and the masks saved; it previews on the paint items worn here, and saves to the server (rp:paint).
const PAINT_URL = "fw://resources/roleplay/client/paint.html";
let paintView = -1;
const paintPreviewed = new Set(); // items whose masks the page changed here
function paintItems() {
    const chosen = (Character.getLook() || {}).chosen || {};
    return { head: chosen["22"], body: chosen["23"] };
}
function endPaintPreview() {
    for (const item of paintPreviewed) {
        setPaint(item, "head", null);
        setPaint(item, "body", null);
        delete appliedPaint[item];
    }
    paintPreviewed.clear();
    applyPaintTable();
}
function closePaint() {
    if (hasNative()) Native.call("paint.freeze", "0");
    endPaintPreview();
    endColorPreview();
    Camera.portrait(false);
    if (paintView >= 0) {
        Web.destroyView(paintView);
        paintView = -1;
    }
}
function openPaint(saved) {
    if (!hasNative()) {
        console.log("[ROLEPLAY] painting needs a newer client (restart the game)");
        return;
    }
    if (paintView >= 0) {
        Web.focusView(paintView);
        return;
    }
    paintView = Web.createView(PAINT_URL, { focus: true, visible: true });
    const view = paintView;
    Web.on(view, "ready", () => {
        const look = Character.getLook() || {};
        const chosen = look.chosen || {};
        const first = (item, k) => {
            const info = item ? Character.getItemColors(item) : null;
            return info && info.colors ? info.colors[k] : null;
        };
        Web.emit(view, "rp:paintSetup", {
            colors: { skin: first(chosen["21"], 0), paint: (saved && saved.colors && saved.colors[0]) || first(chosen["24"], 0) },
            saved: saved || {},
        });
        const sex = look.male === false ? ["female", "f"] : ["male", "m"];
        const root = "blue/baked/characterart/player";
        for (const [part, path] of [["body", `${root}/body/${sex[0]}/p_body_01_${sex[1]}/p_body_01_${sex[1]}.mmb`],
                                    ["head", `${root}/head/${sex[0]}/p_head_01_${sex[1]}/p_head_01_${sex[1]}.mmb`]]) {
            Web.emit(view, "rp:paintModel", { part, mmb: Native.call("paint.model", path) });
        }
    });
    // The page skins the meshes with our character's drawn bones and projects the brush with the game's
    // camera (game/paint_pose.h): bone names once, then the pose every frame it asks.
    Web.on(view, "bones", (payload) => safely("paint bones", payload, (names) => {
        Web.emit(view, "rp:paintBones", { indices: JSON.parse(Native.call("paint.bones", JSON.stringify(names)) || "[]") });
    }));
    Web.on(view, "freeze", (on) => Native.call("paint.freeze", on === true || on === "true" ? "1" : "0"));
    Web.on(view, "pose", (payload) => safely("paint pose", payload, (indices) => {
        Web.emit(view, "rp:paintPose", { pose: Native.call("paint.pose", JSON.stringify(indices)) });
    }));
    // The page's camera: {distance, look (height aimed at, m), orbit (radians)}; the character right of the panel.
    Web.on(view, "camera", (payload) => safely("paint camera", payload, (c) => {
        const distance = Math.max(0.25, Math.min(6, Number(c.distance) || 4));
        const look = Math.max(0.1, Math.min(3.2, Number(c.look) || 1.45));
        Camera.portrait(true, { distance, height: look + 0.06 * distance, look, side: 0.08 * distance, orbit: Number(c.orbit) || 0 });
    }));
    // The paint's colour: four [r, g, b] on the worn slot 24 item, here only until saved.
    Web.on(view, "paintColor", (payload) => safely("paint colour", payload, ({ colors }) => {
        const item = ((Character.getLook() || {}).chosen || {})["24"];
        if (!item || !Array.isArray(colors)) return;
        previewed.add(item);
        pendingColors[item] = colors;
        if (!previewTimers[item]) flushColors(item);
    }));
    const safely = (what, payload, fn) => {
        try {
            fn(parsed(payload));
        } catch (e) {
            console.log(`[ROLEPLAY] bad ${what}: ${e}`);
        }
    };
    Web.on(view, "preview", (payload) => safely("paint preview", payload, (masks) => {
        const items = paintItems();
        for (const part of ["head", "body"]) {
            if (!(part in masks) || !items[part]) continue;
            paintPreviewed.add(items[part]);
            setPaint(items[part], part, masks[part], true);
        }
    }));
    Web.on(view, "previewOff", () => endPaintPreview());
    Web.on(view, "save", (payload) => safely("paint save", payload, (masks) => {
        Events.emitServer("rp:paint", { head: masks.head || null, body: masks.body || null, colors: masks.colors || null });
    }));
    Web.on(view, "close", () => closePaint());
}
Events.on("rp:paintSaved", (payload) => {
    const result = parsed(payload) || {};
    if (paintView >= 0) Web.emit(paintView, "rp:paintSaved", result);
});
Events.on("rp:paintMine", (payload) => {
    let saved = {};
    try {
        saved = parsed(payload) || {};
    } catch (e) {
        console.log(`[ROLEPLAY] bad saved paint: ${e}`);
    }
    whenReady(() => openPaint(saved));
});
Events.on("chatSend", (text) => {
    if (typeof text === "string" && text.trim() === "/paint") {
        Events.emitServer("rp:paintMine", {});
        return false;
    }
});

// Who we are, asked once in the world (on join, and again after a reload of the resource): sent
// earlier, during the load, the server has no player for us yet and drops it. Asked again until it answers.
let answeredByServer = false;
whenReady(() => {
    const ask = () => {
        if (answeredByServer) return;
        Events.emitServer("rp:hello", {});
        setTimeout(ask, 5000);
    };
    ask();
});

console.log("[ROLEPLAY] client started");
