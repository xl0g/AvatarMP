#include "profile.h"
#include "watchdog.h"

#include <cstdio>

namespace AvatarMP::Core {
    namespace {
        constexpr int kSlots = static_cast<int>(ProfileSlot::Count);
        std::atomic<int64_t> gTicks[kSlots] {};
        std::atomic<int64_t> gCalls[kSlots] {};
        const char *const kNames[kSlots] = {"update", "render", "overlay", "anim hook", "server tick", "module tick", "npc hook", "frame"};
    } // namespace

    void ProfileAdd(ProfileSlot slot, int64_t ticks) {
        const int i = static_cast<int>(slot);
        gTicks[i].fetch_add(ticks, std::memory_order_relaxed);
        gCalls[i].fetch_add(1, std::memory_order_relaxed);
        if (slot == ProfileSlot::ServerTick) {
            Watchdog::ServerBeat();
        }
    }

    std::string ProfileReport() {
        LARGE_INTEGER frequency;
        QueryPerformanceFrequency(&frequency);
        std::string out;
        char part[96];
        for (int i = 0; i < kSlots; ++i) {
            const int64_t ticks = gTicks[i].exchange(0, std::memory_order_relaxed);
            const int64_t calls = gCalls[i].exchange(0, std::memory_order_relaxed);
            if (!calls) {
                continue;
            }
            std::snprintf(part, sizeof(part), "%s%s %.0f ms (%lld)", out.empty() ? "" : ", ", kNames[i], 1000.0 * static_cast<double>(ticks) / static_cast<double>(frequency.QuadPart), static_cast<long long>(calls));
            out += part;
        }
        return out;
    }
} // namespace AvatarMP::Core
