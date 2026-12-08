// Enemies example - client script: the chat commands, sent to the server.
Events.on("chatSend", (text) => {
    if (typeof text !== "string") return;
    const words = text.trim().split(/\s+/);
    if (words[0] === "/enemies") {
        Events.emitServer("enemies:spawn", { count: Number(words[1]) || 3 });
        return false;
    }
    if (words[0] === "/spawn") {
        Events.emitServer("enemies:spawnOne", { name: words[1] || "", count: Number(words[2]) || 1 });
        return false;
    }
    if (words[0] === "/clearenemies") {
        Events.emitServer("enemies:clear", {});
        return false;
    }
});
