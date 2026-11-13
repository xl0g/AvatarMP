// Freeroam gamemode - server script.

Events.on("resourceStart", (resourceName) => {
    if (resourceName !== "freeroam") return;
    console.log("[FREEROAM] Started");
});
