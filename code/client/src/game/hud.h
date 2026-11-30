#pragma once

namespace AvatarMP::Game {
    // One piece of the game's HUD (docs/re/world_control.md 1b): Gfx_MovablePieceID by name ("Compass",
    // "Tutorials", "QuestTracker"...), the override the game's own "Set UI Piece Enabled" node writes.
    // Enabled puts the player's own setting back. False when the game has no piece of that name.
    // Client main thread. (The whole HUD: SetHudHidden, game/server_world.h.)
    bool SetHudPiece(const char *name, bool enabled);
} // namespace AvatarMP::Game
