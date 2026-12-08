// Inventory example - client script.
// The game plays as usual; the server checks and keeps what matters. Each harvest the game gives is
// reported (Inventory.captureHarvest) and the server checks it before keeping it (inv:items, shown with
// F2 or "/inv").

const PAGE_URL = "fw://resources/inventory/client/inventory.html";

let items = [];
let view = -1;

const parsed = (payload) => (typeof payload === "string" ? JSON.parse(payload) : payload);

function show() {
    if (view >= 0) Web.emit(view, "inv:items", { items });
}

function close() {
    if (view >= 0) {
        Web.destroyView(view);
        view = -1;
    }
}

function open() {
    if (view >= 0) {
        close();
        return;
    }
    view = Web.createView(PAGE_URL, { focus: true, visible: true });
    Web.on(view, "ready", show);
    Web.on(view, "close", close);
    Web.on(view, "drop", (payload) => {
        try {
            const { item, count } = parsed(payload);
            Events.emitServer("inv:drop", { item: String(item), count: Number(count) || 1 });
        } catch (e) {
            console.log(`[INVENTORY] bad drop: ${e}`);
        }
    });
}

let answered = false;
Events.on("inv:items", (payload) => {
    answered = true;
    items = parsed(payload).items || [];
    show();
});

// Picked up: a line in the chat (the page may be closed).
Events.on("inv:gained", (payload) => {
    const got = parsed(payload).items || [];
    if (view >= 0) Web.emit(view, "inv:gained", { items: got });
});

Key.bind("f2", "down", open);

Events.on("chatSend", (text) => {
    if (typeof text !== "string") return;
    const words = text.trim().split(/\s+/);
    if (words[0] === "/inv") {
        open();
        return false;
    }
    if (words[0] === "/give") {
        Events.emitServer("inv:give", { item: words[1] || "", count: Number(words[2]) || 1 });
        return false;
    }
});

// Harvests: reported to the server as the game gives them.
if (typeof Inventory !== "undefined") {
    setInterval(() => {
        Inventory.captureHarvest(true); // again each time: a reloaded game module starts with it off
        const got = Inventory.takeHarvests();
        if (got && got.length) Events.emitServer("inv:harvest", { items: got.slice(0, 8) });
    }, 250);
} else {
    console.log("[INVENTORY] no Inventory native in this client: harvests not reported");
}

// The list, asked until the server answers (it drops what comes before our player exists).
let asked = 0;
const ask = setInterval(() => {
    if (answered || ++asked > 12) {
        clearInterval(ask);
        return;
    }
    Events.emitServer("inv:hello", {});
}, 5000);
Events.emitServer("inv:hello", {});

console.log("[INVENTORY] client started");
