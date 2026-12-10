// Deathmatch-lite - client script: the /dm chat command sent to the server, and the scoreboard held on Tab
// (its content comes from the server, UI.scoreboard).
Events.on("chatSend", (text) => {
    if (typeof text !== "string") return;
    const words = text.trim().split(/\s+/);
    if (words[0] === "/dm") {
        Events.emitServer("dm:command", { args: words.slice(1) });
        return false;
    }
});

Key.bind("tab", "down", () => UI.showScoreboard(true));
Key.bind("tab", "up", () => UI.showScoreboard(false));
