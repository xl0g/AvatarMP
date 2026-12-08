#pragma once

namespace AvatarMP::Game {
    // Probe (docs/re/native/replication.md 6.4): logs, in the trace, the block payloads the game's
    // server receives from its peers (0x142A74870), to learn the layout of the forward entries that
    // relay on-foot blocks to the observers. Hooked once; it logs a bounded number of entries.
    bool InitRelayProbe();
} // namespace AvatarMP::Game
