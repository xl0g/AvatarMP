#pragma once

#include <string>
#include <vector>

// The game's client notifications by type (docs/re/hud_popups.md): each type's own "enabled" setting,
// which the game checks before it queues one. Names are the game's ("RecipeUnlocked",
// "SkillPointIncrease", "ItemReceived"...), or event:N / critical:N / log:N.
namespace AvatarMP::Game {
    // Any thread: a type turned off, or given back to the game's own setting. False: no such name.
    bool SetNotificationEnabled(const std::string &name, bool enabled);
    // While the HUD is hidden (SetHudHidden), the popups it does not cover are off too: recipes,
    // skill points, items received or removed (issue #2).
    void SetNotificationsHiddenWithHud(bool hidden);
    // Lines for the console: each type changed, and what the game has now.
    std::vector<std::string> NotificationsInfo();
    // Client main thread, every frame (PollFrame): the settings written while the world is up.
    void NotificationsFrame();
} // namespace AvatarMP::Game
