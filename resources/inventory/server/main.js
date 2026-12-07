// Inventory example - server script.
// The server owns every player's items (inventory.db, one row per item and account). Clients only ask:
//   inv:hello            -> inv:items, the whole list
//   inv:harvest {items}  -> what the game would have given for a harvest (checked, then added)
//   inv:drop {item, n}   -> taken out
// "/give <item> [count]" in the chat: admins only (inventory.json beside the server: {"admins": [accountId]}).

const { DatabaseSync } = process.getBuiltinModule("node:sqlite");
const fs = process.getBuiltinModule("node:fs");

const db = new DatabaseSync("inventory.db");
db.exec(`CREATE TABLE IF NOT EXISTS items (
    account TEXT NOT NULL,
    item    TEXT NOT NULL,
    count   INTEGER NOT NULL,
    updated INTEGER NOT NULL,
    PRIMARY KEY (account, item)
)`);
const selectItems = db.prepare("SELECT item, count FROM items WHERE account = ? AND count > 0 ORDER BY item");
const selectCount = db.prepare("SELECT count FROM items WHERE account = ? AND item = ?");
const addCount = db.prepare(`INSERT INTO items (account, item, count, updated) VALUES (?, ?, ?, ?)
    ON CONFLICT(account, item) DO UPDATE SET count = count + excluded.count, updated = excluded.updated`);
const setCount = db.prepare("UPDATE items SET count = ?, updated = ? WHERE account = ? AND item = ?");
const deleteItem = db.prepare("DELETE FROM items WHERE account = ? AND item = ?");

const MAX_STACK = 9999;

function config() {
    try {
        return JSON.parse(fs.readFileSync("inventory.json", "utf8"));
    } catch {
        return {};
    }
}
const isAdmin = (player) => !!player.accountId && (config().admins || []).includes(player.accountId);

// Item names the game uses: letters, digits, _ - . only.
const isItemName = (v) => typeof v === "string" && v.length >= 3 && v.length <= 96 && /^[\w.\-]+$/.test(v);
// What harvesting can give: the game's crafting, food and ammo materials.
const HARVESTABLE = /^item_(craftingmaterial|ammocomponent|foodmaterial|food|ingredient)_/;

function send(player, event, data) {
    player.emit(event, JSON.stringify(data));
}
const payloadOf = (payload) => (typeof payload === "string" ? JSON.parse(payload || "{}") : payload || {});

function items(account) {
    return selectItems.all(account).map((r) => ({ item: r.item, count: r.count }));
}
function sendItems(player) {
    if (player.accountId) send(player, "inv:items", { items: items(player.accountId) });
}

function add(account, item, count) {
    const now = selectCount.get(account, item);
    const room = MAX_STACK - (now ? now.count : 0);
    const n = Math.max(0, Math.min(count, room));
    if (n > 0) addCount.run(account, item, n, Date.now());
    return n;
}
function take(account, item, count) {
    const now = selectCount.get(account, item);
    if (!now || now.count < count) return false;
    if (now.count === count) deleteItem.run(account, item);
    else setCount.run(now.count - count, Date.now(), account, item);
    return true;
}

// Harvests: at most 20 items in 10 s per player (a plant takes a few seconds to pick).
const harvestLog = new Map(); // account -> [times]
function harvestAllowed(account, n) {
    const now = Date.now();
    const times = (harvestLog.get(account) || []).filter((t) => now - t < 10000);
    if (times.length + n > 20) {
        harvestLog.set(account, times);
        return false;
    }
    for (let i = 0; i < n; i++) times.push(now);
    harvestLog.set(account, times);
    return true;
}

Events.onClient("inv:hello", (player) => sendItems(player));

Events.onClient("inv:harvest", (player, payload) => {
    const account = player.accountId;
    if (!account) return;
    let list;
    try {
        list = payloadOf(payload).items;
    } catch {
        return;
    }
    if (!Array.isArray(list) || !list.length || list.length > 8) return;
    const got = [];
    for (const entry of list) {
        const item = entry && entry.item;
        const count = Math.floor(Number(entry && entry.count) || 0);
        if (!isItemName(item) || !HARVESTABLE.test(item) || count < 1 || count > 10) {
            console.log(`[INVENTORY] ${account}: refused harvest ${JSON.stringify(entry)}`);
            continue;
        }
        if (!harvestAllowed(account, count)) {
            console.log(`[INVENTORY] ${account}: harvesting too fast, ${item} x${count} refused`);
            continue;
        }
        const n = add(account, item, count);
        if (n) got.push({ item, count: n });
    }
    if (got.length) {
        console.log(`[INVENTORY] ${account} harvested ${got.map((g) => `${g.item} x${g.count}`).join(", ")}`);
        send(player, "inv:gained", { items: got });
        sendItems(player);
    }
});

Events.onClient("inv:drop", (player, payload) => {
    const account = player.accountId;
    let data;
    try {
        data = payloadOf(payload);
    } catch {
        return;
    }
    const count = Math.floor(Number(data.count) || 0);
    if (!account || !isItemName(data.item) || count < 1) return;
    if (take(account, data.item, count)) console.log(`[INVENTORY] ${account} dropped ${data.item} x${count}`);
    sendItems(player);
});

// /give <item> [count] (from the client script, which keeps the command out of the chat).
Events.onClient("inv:give", (player, payload) => {
    let data;
    try {
        data = payloadOf(payload);
    } catch {
        return;
    }
    if (!isAdmin(player)) {
        Chat.sendToPlayer(player, "/give: admins only.");
        console.log(`[INVENTORY] ${player.accountId || "?"} tried /give (not an admin)`);
        return;
    }
    const count = Math.max(1, Math.min(MAX_STACK, Math.floor(Number(data.count) || 1)));
    if (!isItemName(data.item)) {
        Chat.sendToPlayer(player, "Usage: /give <item> [count]");
        return;
    }
    const n = add(player.accountId, data.item, count);
    Chat.sendToPlayer(player, `Given: ${data.item} x${n}.`);
    console.log(`[INVENTORY] ${player.accountId} gave themselves ${data.item} x${n}`);
    sendItems(player);
});

console.log("[INVENTORY] server started");
