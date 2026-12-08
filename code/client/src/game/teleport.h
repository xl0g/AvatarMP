#pragma once

#include <cstdint>
#include <string>

namespace AvatarMP::Game {
    // The agent's teleport controller, tp = *(agent+0x6A8) (docs/re/teleport_controller.md): a state
    // machine the server ticks (vf+0x30). While it is busy (state 2..6) the agent takes no movement
    // block and its entity is pinned to the target, so a controller left busy is a character that
    // stands still on every observer. Everything here runs on the game's server thread.
    struct TeleportInfo {
        bool present  = false; // the agent has a controller and it could be read
        int state     = -1;    // tp+0xC8: 0 idle, 1 delay, 2 wait for the world, 3 move, 5 wait for the client, 4/6 finish
        int wait      = 0;     // tp+0xD0: the phase state 6 waits to be cleared
        bool done     = false; // tp+0xD4: the client's "teleport done"
        bool instant  = false; // tp+0xD5: skip the client round trip (never cleared by the game)
        float target[3] {};    // tp+0x78
        int areaListA = -1;    // what state 2 waits on: *(world+0x1F8) +0xD8 and +0xE8 (-1: unread)
        int areaListB = -1;
    };

    TeleportInfo ReadTeleport(uintptr_t agent);
    inline bool TeleportBusy(const TeleportInfo &info) {
        return info.present && info.state >= 2 && info.state <= 6;
    }
    // One trace line of the above.
    std::string TeleportDebug(uintptr_t agent);

    // A native teleport of one of our characters (no game client) to pos/heading, instant: the
    // controller places the agent itself (agent vf+0x190) and goes back to idle on the next tick,
    // without the client round trip. Not instant (the local player's character, which has the game's
    // client): the game's own teleport, world loaded around the target and the client answering. The
    // instant flag stays set once written, so never instant on the local player. False when the
    // controller refused (busy) or faulted.
    bool RequestTeleport(uintptr_t agent, const float position[3], float heading, bool instant = true);

    // A controller held in state 2 by the world's area lists (they do not empty on our game server):
    // runs what state 2's instant branch runs (apply vf+0x38, finish vf+0x40, state 6), so it goes
    // back to idle on the next tick. False when not in state 2 or on a fault.
    bool ForceFinishTeleport(uintptr_t agent);
} // namespace AvatarMP::Game
