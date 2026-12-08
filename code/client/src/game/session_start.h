#pragma once

namespace AvatarMP::Game {
    // Starting the game world from the mod, as FiveM does (docs/re/session_start.md): once the
    // player is connected, the main menu's "Continue" is done for them. Hooks RClient_Module::Update
    // (the main thread, menus included).
    bool InitSessionStart();

    // From the main menu, start the world with the last used character (its progress is never
    // stored: session_guard). Nothing happens if the world is already up.
    void RequestSessionStart();
    // Whether the game is in its in-game stage (the world, past menus and loading).
    bool IsInGameStage();
    // Whether the world has started this run (the loading or in-game stage reached once): before it,
    // the game's own boot stores must go through (session_guard).
    bool WorldStarted();
} // namespace AvatarMP::Game
