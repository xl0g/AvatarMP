// Freeroam gamemode - server script.

Events.on("resourceStart", (resourceName) => {
    if (resourceName !== "freeroam") return;
    console.log("[FREEROAM] Started");
});

// /form: any NPC config of the game as the player's body (docs/design/forms.md). A few named
// characters by a short name; the _no_aggro configs keep them from acting as enemies.
const FORM_ALIASES = {
    mercer: "rda_human_villain_no_aggro",
    harding: "rda_human_general_no_aggro",
    alba: "human_resistance_albacortez",
    deluca: "human_resistance_louisdeluca",
};

// /e <name | number> [loop] and /e stop (the client lists them with /e alone).
Events.onClient("freeroam:emote", (player, data) => {
    const words = String((data && data.text) || "").trim().split(/\s+/).filter(Boolean);
    if (!words.length) return;
    if (words.length === 1 && words[0].toLowerCase() === "stop") {
        Players.stopEmote(player);
        return;
    }
    const loop = words.length > 1 && words[words.length - 1].toLowerCase() === "loop";
    const name = (loop ? words.slice(0, -1) : words).join(" ");
    if (!/^[A-Za-z0-9 _'-]{1,63}$/.test(name)) {
        Chat.sendToPlayer(player, "Not an emote name.");
        return;
    }
    if (!Players.playEmote(player, name, { loop })) {
        Chat.sendToPlayer(player, `Could not play ${name}.`);
    }
});

Events.onClient("freeroam:form", (player, data) => {
    const word = String((data && data.name) || "").trim().toLowerCase();
    if (!word) {
        Chat.sendToPlayer(player, "/form <npc config> or /form off. Short names: " + Object.keys(FORM_ALIASES).join(", "));
        return;
    }
    if (word === "off") {
        Players.setForm(player, null);
        Chat.sendToPlayer(player, "Back to your character.");
        return;
    }
    const config = FORM_ALIASES[word] || word;
    if (!/^[a-z0-9_']{1,63}$/.test(config)) {
        Chat.sendToPlayer(player, "Not an NPC config name.");
        return;
    }
    const sent = Players.setForm(player, config);
    Chat.sendToPlayer(player, sent ? `Playing ${config} (/form off to come back).` : `Could not play ${config}.`);
});
