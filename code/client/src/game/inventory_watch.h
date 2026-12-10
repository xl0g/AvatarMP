#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    // Every item the game adds to an inventory, in the trace (name, kind, pouch, reason): to see what
    // harvesting, looting, cooking and crafting give (docs/re/item_catalog.md section 4).
    bool InitInventoryWatch();

    // Harvest reports: what harvesting gives (AddItem, reason 0x18) handed to the scripts too, for the
    // server to check and keep. mode 0: off (default); 1: the game keeps it as well (Inventory.captureHarvest);
    // 2: the game's add skipped (test). Any thread.
    struct HarvestedItem {
        std::string item;
        uint32_t count;
    };
    void SetHarvestCapture(int mode);
    int HarvestCapture();
    // What was harvested since the last call.
    std::vector<HarvestedItem> TakeHarvests();
    // Our character's inventory and wallet, as events for the server to check (resources/inventory): items
    // added or taken (reason: the game's add/remove reason, docs/re/item_catalog.md 2.3) and wallet
    // amounts changed (wallet: true, amount: the new count, reason -1).
    struct InventoryEvent {
        std::string item;
        int64_t delta;
        int64_t amount; // -1 when not known
        uint32_t reason;
        bool wallet;
    };
    // Game's server thread, every tick, with our character's server agent.
    void InventoryWatchServerTick(uintptr_t localAgent);
    // Any thread: the events since the last call.
    std::vector<InventoryEvent> TakeInventoryEvents();
    // The scripts' entry (Inventory.call(op, args)), answered as JSON text: "events" (TakeInventoryEvents),
    // "wallet" ({item: amount}, as last read), "stock" (wallet and pouch items), "sync" (the server's
    // counts the game is made to match, below), "syncstate" (the last sync's report). New operations go
    // here, in the game module.
    //
    // sync: args {items: {name: count}, prefixes: ["item_food_", ...], resend?: bool}. On the game's
    // server thread (InventoryWatchServerTick), once the character's inventory is loaded (12 s after a new
    // agent, wallet read), every item whose name starts with a prefix is made to hold the server's count
    // (0 when the server does not list it): wallet items through SetWalletAmount (plus their marker item
    // added or removed), other items added or removed one by one, notifications off. Only item kinds
    // Material (0), Stackable (3) and Food (17) in pouches 0, 1, 2, 3 and 12 are touched: never quest
    // items, gear, weapons, tools or anything worn. What the sync itself changes is not reported back as
    // events. A new sync is applied again; a resend only when it differs from the last one or the agent
    // changed (a respawn, a reloaded game module).
    std::string InventoryCall(const std::string &op, const std::string &args);

    // Counts so far (console "invwatch").
    std::string DescribeInventoryWatch();
} // namespace AvatarMP::Game
