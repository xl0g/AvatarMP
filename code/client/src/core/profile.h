#pragma once

#include <utils/safe_win32.h>

#include <atomic>
#include <cstdint>
#include <string>

namespace AvatarMP::Core {
    // Where the mod's time goes, summed over every thread and reported every 5 seconds with the
    // frame trace: per part, the milliseconds spent and how many times it ran.
    enum class ProfileSlot : int {
        Update,      // Framework update (networking, players) on the presenting thread
        Render,      // overlay render
        Overlay,     // ImGui draw submission
        AnimHook,    // our work in the per-agent animation update
        ServerTick,  // our work in the game server's tick
        ModuleTick,  // our work in RClient_Module::Update
        NpcHook,     // our work in ClientNPCController::Update
        Frame,       // between two presents (the whole frame)
        Count
    };

    void ProfileAdd(ProfileSlot slot, int64_t ticks);
    std::string ProfileReport();

    class ProfileScope {
      public:
        explicit ProfileScope(ProfileSlot slot): _slot(slot) {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            _start = now.QuadPart;
        }
        ~ProfileScope() {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            ProfileAdd(_slot, now.QuadPart - _start);
        }

      private:
        ProfileSlot _slot;
        int64_t _start;
    };
} // namespace AvatarMP::Core
