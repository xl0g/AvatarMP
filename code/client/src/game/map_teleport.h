#pragma once

#include <cstdint>
#include <string>

namespace AvatarMP::Game {
    // Teleport of our character to the map's waypoint, or else to the last custom marker
    // (docs/re/map_marker.md), placed on the ground found by a downward ray cast.
    //
    //   request ──main thread──▶ target read ── ground hit ──▶ teleport to the ground
    //                                        └─ no hit (far, not streamed) ──▶ teleport to the marker's
    //                                           height, then cast every frame there until the ground is
    //                                           found (20 s), and teleport onto it

    // Any thread. Returns a line saying what was found (or why nothing).
    std::string RequestMapTeleport();
    // Where the waypoint or marker is: false when there is none. Main thread.
    bool ReadMapTarget(float out[3], bool *waypoint);
    // The ground under (x, z): of the surfaces downward casts from high up find, the one nearest hint (NAN:
    // the top one). Main thread.
    bool GroundHeight(float x, float z, float *y, float hint);

    // Which of the local entity's pointers leads to an object holding markers (a check after an update).
    std::string FindMapComponent();
    // Main thread, every frame.
    void MapTeleportFrame();
    // Game's server thread, every tick, with our character's server agent: the teleports asked for.
    void MapTeleportServerTick(uintptr_t localAgent);
} // namespace AvatarMP::Game
