// Inventory example - server script.
// The game plays as usual; the server checks and keeps what matters, like FiveM resources do. The client
// reports every change of its character's items (Inventory.call("events")): the server keeps its own
// count of the items it tracks (inventory.db) and checks each change:
//   gains   - a harvest (reason 0x18) only for harvestable items, at a human rate; other gains are
//             kept and logged with their reason, at most a few a minute
//   uses    - eating, crafting, cooking take from the server's count; using more than the server knows
//             is logged as a mismatch (and refused once the game's counts follow the server's)
// The first time an account is seen, what the game says it owns (wallet counts and pouch items) is
// taken as its starting stock. "/give <item> [count]": admins only (inventory.json beside the server:
// {"admins": [...]}).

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
db.exec(`CREATE TABLE IF NOT EXISTS accounts (
    account  TEXT PRIMARY KEY,
    imported INTEGER NOT NULL DEFAULT 0
)`);
db.exec(`CREATE TABLE IF NOT EXISTS log (
    at      INTEGER NOT NULL,
    account TEXT NOT NULL,
    item    TEXT NOT NULL,
    delta   INTEGER NOT NULL,
    reason  INTEGER NOT NULL,
    verdict TEXT NOT NULL
)`);
const selectItems = db.prepare("SELECT item, count FROM items WHERE account = ? AND count > 0 ORDER BY item");
const selectCount = db.prepare("SELECT count FROM items WHERE account = ? AND item = ?");
const addCount = db.prepare(`INSERT INTO items (account, item, count, updated) VALUES (?, ?, ?, ?)
    ON CONFLICT(account, item) DO UPDATE SET count = count + excluded.count, updated = excluded.updated`);
const setCount = db.prepare("UPDATE items SET count = ?, updated = ? WHERE account = ? AND item = ?");
const deleteItem = db.prepare("DELETE FROM items WHERE account = ? AND item = ?");
const selectAccount = db.prepare("SELECT imported FROM accounts WHERE account = ?");
const markImported = db.prepare("INSERT INTO accounts (account, imported) VALUES (?, 1) ON CONFLICT(account) DO UPDATE SET imported = 1");
const writeLog = db.prepare("INSERT INTO log (at, account, item, delta, reason, verdict) VALUES (?, ?, ?, ?, ?, ?)");

const MAX_STACK = 9999;
const REASON = { harvest: 0x18, harvestAgent: 0x19, fieldCraft: 0x1a, assemblyCraft: 0x1b, quickSlot: 0x20, consume: 0x3a };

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
// What the server keeps: materials, food and ingredients. (Ammunition is the game's for now.)
const TRACKED = /^(item_craftingmaterial|item_ammocomponent|item_cookingingredient|item_foodmaterial|item_food|item_consumable|mount_food)_/;
// What a harvest can give.
const HARVESTABLE = /^(item_craftingmaterial|item_ammocomponent|item_cookingingredient|item_foodmaterial)_/;

function send(player, event, data) {
    player.emit(event, JSON.stringify(data));
}
const payloadOf = (payload) => (typeof payload === "string" ? JSON.parse(payload || "{}") : payload || {});

function items(account) {
    return selectItems.all(account).map((r) => ({ item: r.item, count: r.count }));
}
function sendItems(player, hello) {
    if (player.accountId) send(player, "inv:items", { items: items(player.accountId), hello: !!hello });
}
function countOf(account, item) {
    const row = selectCount.get(account, item);
    return row ? row.count : 0;
}
function add(account, item, count) {
    const n = Math.max(0, Math.min(count, MAX_STACK - countOf(account, item)));
    if (n > 0) addCount.run(account, item, n, Date.now());
    return n;
}
// Takes up to count; returns how many were there.
function take(account, item, count) {
    const now = countOf(account, item);
    const n = Math.min(now, count);
    if (n <= 0) return 0;
    if (n === now) deleteItem.run(account, item);
    else setCount.run(now - n, Date.now(), account, item);
    return n;
}

// Rates, per account: how many of a kind of gain in a sliding window.
const windows = new Map(); // `${account}:${kind}` -> [times]
function allow(account, kind, n, limit, ms) {
    const key = `${account}:${kind}`;
    const now = Date.now();
    const times = (windows.get(key) || []).filter((t) => now - t < ms);
    if (times.length + n > limit) {
        windows.set(key, times);
        return false;
    }
    for (let i = 0; i < n; i++) times.push(now);
    windows.set(key, times);
    return true;
}

function judge(account, e) {
    const item = e.item, delta = e.delta, reason = e.reason;
    if (delta > 0) {
        if (reason === REASON.harvest) {
            if (!HARVESTABLE.test(item) || delta > 10) return { verdict: "refused: not harvestable" };
            if (!allow(account, "harvest", delta, 20, 10000)) return { verdict: "refused: harvesting too fast" };
            return { verdict: "harvest", added: add(account, item, delta) };
        }
        if (!allow(account, "other", delta, 30, 60000)) return { verdict: `refused: too many gains (reason ${reason})` };
        return { verdict: `gain (reason ${reason})`, added: add(account, item, delta) };
    }
    const wanted = -delta;
    const taken = take(account, item, wanted);
    if (taken < wanted) return { verdict: `MISMATCH: used ${wanted}, the server had ${taken} (reason ${reason})`, taken };
    return { verdict: `used (reason ${reason})`, taken };
}

Events.onClient("inv:hello", (player, payload) => {
    const account = player.accountId;
    if (!account) return;
    let data = {};
    try {
        data = payloadOf(payload);
    } catch {}
    // First time: what the game says we own (wallet counts and pouch items) is the starting stock.
    const known = selectAccount.get(account);
    const stock = data.stock || data.wallet;
    if ((!known || !known.imported) && stock && typeof stock === "object" && Object.keys(stock).length) {
        let n = 0;
        for (const [item, amount] of Object.entries(stock)) {
            const count = Math.floor(Number(amount) || 0);
            if (isItemName(item) && TRACKED.test(item) && count > 0) n += add(account, item, Math.min(count, MAX_STACK)) ? 1 : 0;
        }
        markImported.run(account);
        console.log(`[INVENTORY] ${account}: first visit, ${n} item kinds taken from the game as starting stock`);
    }
    sendItems(player, true);
});

Events.onClient("inv:events", (player, payload) => {
    const account = player.accountId;
    if (!account) return;
    let list;
    try {
        list = payloadOf(payload).events;
    } catch {
        return;
    }
    if (!Array.isArray(list) || !list.length || list.length > 64) return;
    const gained = [];
    let changed = false;
    for (const e of list) {
        if (!e || !isItemName(e.item) || !TRACKED.test(e.item)) continue;
        const delta = Math.trunc(Number(e.delta) || 0);
        const reason = Math.trunc(Number(e.reason));
        if (!delta || Math.abs(delta) > MAX_STACK) continue;
        const result = judge(account, { item: e.item, delta, reason: Number.isFinite(reason) ? reason : -1 });
        writeLog.run(Date.now(), account, e.item, delta, Number.isFinite(reason) ? reason : -1, result.verdict);
        console.log(`[INVENTORY] ${account}: ${e.item} ${delta > 0 ? "+" : ""}${delta} -> ${result.verdict}`);
        if (result.added) gained.push({ item: e.item, count: result.added });
        if (result.added || result.taken) changed = true;
    }
    if (gained.length) send(player, "inv:gained", { items: gained });
    if (changed) sendItems(player);
});

// Harvests from a client without Inventory.call (older client): checked the same way.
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
    const gained = [];
    for (const entry of list) {
        if (!entry || !isItemName(entry.item)) continue;
        const delta = Math.floor(Number(entry.count) || 0);
        if (delta < 1) continue;
        const result = judge(account, { item: entry.item, delta, reason: REASON.harvest });
        console.log(`[INVENTORY] ${account}: ${entry.item} +${delta} -> ${result.verdict}`);
        if (result.added) gained.push({ item: entry.item, count: result.added });
    }
    if (gained.length) {
        send(player, "inv:gained", { items: gained });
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
