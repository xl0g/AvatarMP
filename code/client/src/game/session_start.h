#pragma once

#include <string>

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
    // Where the game's own start is, for the loading screen: one line ("Game start: choosing the
    // profile (24/26)"), and whether it has not moved for 20 s (then the line says what it waits on).
    // Empty once the world started. Any thread.
    struct BootStatus {
        std::string text;
        bool stuck = false;
    };
    BootStatus GetBootStatus();
    // The game's own world loading (docs/re/world_load_progress.md): its tracker's phase (0 idle .. 14
    // finished), the fraction its loading bar shows, and the step the streaming waits on ("Loading terrain").
    // active is false while its tracker is idle. Read without calling the game; any thread.
    struct WorldLoad {
        bool active    = false;
        int phase      = 0;
        float progress = 0.0f;
        std::string step;
    };
    WorldLoad GetWorldLoad();

    // The game's boot is over (its main menu or the world reached). Any thread.
    bool BootDone();
} // namespace AvatarMP::Game
