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
    // "wallet" ({item: amount}, as last read). New operations go here, in the game module.
    std::string InventoryCall(const std::string &op, const std::string &args);

    // Counts so far (console "invwatch").
    std::string DescribeInventoryWatch();
} // namespace AvatarMP::Game
