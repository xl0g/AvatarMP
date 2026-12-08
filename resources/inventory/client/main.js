// Inventory example - client script.
// The game plays as usual; the server checks and keeps what matters. Every change of the character's
// items (harvests, eating, crafting) is reported; the server checks it and keeps its own count (inv:items,
// shown with F2 or "/inv").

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

Events.on("inv:items", (payload) => {
    const data = parsed(payload);
    if (data.hello) answered = true;
    items = data.items || [];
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

// The character's item changes, reported for the server to check (Inventory.call: game/inventory_watch.h).
// An older client without it reports harvests only.
const hasCall = typeof Inventory !== "undefined" && typeof Inventory.call === "function";
if (hasCall) {
    setInterval(() => {
        const events = Inventory.call("events");
        for (let i = 0; events && i < events.length; i += 64) Events.emitServer("inv:events", { events: events.slice(i, i + 64) });
    }, 500);
} else if (typeof Inventory !== "undefined") {
    setInterval(() => {
        Inventory.captureHarvest(true); // again each time: a reloaded game module starts with it off
        const got = Inventory.takeHarvests();
        if (got && got.length) Events.emitServer("inv:harvest", { items: got.slice(0, 8) });
    }, 250);
} else {
    console.log("[INVENTORY] no Inventory native in this client: nothing reported");
}

// Hello: the list back, and what the game says we own (the starting stock of a first visit). Asked until
// the server answers (it drops what comes before our player exists) and the stock is read.
let answered = false;
let asked = 0;
function hello() {
    const stock = hasCall ? Inventory.call("stock") || {} : {};
    if (hasCall && !Object.keys(stock).length && asked < 6) return false; // not read yet
    Events.emitServer("inv:hello", { stock });
    return true;
}
const ask = setInterval(() => {
    if (answered || ++asked > 24) {
        clearInterval(ask);
        return;
    }
    hello();
}, 2500);

console.log("[INVENTORY] client started");
