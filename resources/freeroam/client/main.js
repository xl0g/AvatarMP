// Freeroam gamemode - client script.

console.log("[FREEROAM] Client resource started");

// /tpm: our character to the map's waypoint, or else the last marker placed, on the ground (WorldMap native).
Events.on("chatSend", (text) => {
    if (typeof text !== "string" || text.trim() !== "/tpm") return;
    // WorldMap (a client before 2026-12-08 named it Map, over JavaScript's own)
    const worldMap = typeof WorldMap === "object" ? WorldMap : typeof Map === "object" ? Map : null;
    if (worldMap && typeof worldMap.teleportToMarker === "function") {
        console.log("[FREEROAM] " + worldMap.teleportToMarker());
    }
    return false;
});

// /form <npc config | alias>: play that NPC of the game instead of the Na'vi (the server decides,
// Players.setForm); /form off: back to the Na'vi.
Events.on("chatSend", (text) => {
    if (typeof text !== "string") return;
    const words = text.trim().split(/\s+/);
    if (words[0] !== "/form") return;
    Events.emitServer("freeroam:form", { name: words[1] || "" }); // an object: the server drops a bare string
    return false;
});

// /e: the game's emotes; /e <name | number> [loop]: play one (the server decides, Players.playEmote;
// moving stops it); /e stop.
Events.on("chatSend", (text) => {
    if (typeof text !== "string") return;
    const words = text.trim().split(/\s+/);
    if (words[0] !== "/e") return;
    if (words.length === 1) {
        const emotes = typeof Character === "object" && typeof Character.getEmotes === "function" ? Character.getEmotes() : [];
        const names = emotes.map((e) => `${e.n} ${e.name || e.image}`);
        console.log("[FREEROAM] emotes: " + names.join(", "));
        UI.notify(emotes.length ? "Emotes: " + names.slice(0, 40).join(", ") + (names.length > 40 ? " ..." : "") : "No emotes loaded yet.", { duration: 12 });
        return false;
    }
    Events.emitServer("freeroam:emote", { text: words.slice(1).join(" ") });
    return false;
});
