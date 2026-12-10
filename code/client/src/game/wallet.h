#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    // The agent's wallet (docs/re/ammo.md section 1, harvest_food_craft.md section 3): how many of each
    // stackable item (materials, food, ammo) it has. The item a wallet key counts is the item type whose
    // stackable data (type+0x1A8) holds that key at +0x18; keys of no item are named "key:<hex>".
    struct WalletAmount {
        std::string item;
        int64_t amount;
    };
    // Game's server thread.
    std::vector<WalletAmount> ReadWallet(uintptr_t agent);

    // Game's server thread, every tick, with our character's server agent: its wallet compared with the
    // last time, every change kept (TakeWalletChanges). A new agent starts a new baseline.
    void WalletServerTick(uintptr_t localAgent);
    // The same at once, whatever the time since the last read (the inventory sync reads every pending
    // change of the player's before it writes its own). Game's server thread.
    void WalletReadNow(uintptr_t localAgent);
    struct WalletChange {
        std::string item;
        int64_t delta;
        int64_t amount;
    };
    // Any thread: the changes since the last call.
    std::vector<WalletChange> TakeWalletChanges();
    // Any thread: the amounts as the tick last read them.
    std::vector<WalletAmount> LastWallet();
    // Game's server thread: that item's wallet amount set (the game's save untouched). The new amount, or
    // -1 when it could not.
    int64_t SetWalletAmount(uintptr_t agent, const std::string &item, int64_t amount);
    // Whether that item's count lives in the wallet (its marker item's adds and removes are not counts).
    bool IsWalletItem(const std::string &item);
} // namespace AvatarMP::Game
