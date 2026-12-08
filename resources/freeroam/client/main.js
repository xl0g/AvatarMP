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
