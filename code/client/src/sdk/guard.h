#pragma once

// A guarded read or write of game memory: false when it faulted (an object freed under us, a
// layout that moved). `f` must not create objects with destructors (SEH cannot unwind them).
//   uintptr_t world = 0;
//   if (!SDK::Try([&] { world = SDK::At<SDK::C_SpawnManager>(manager)->GetWorld(); })) ...
namespace AvatarMP::SDK {
    template <typename F>
    bool Try(F &&f) {
        __try {
            f();
            return true;
        }
        __except (1 /* EXCEPTION_EXECUTE_HANDLER */) {
            return false;
        }
    }
} // namespace AvatarMP::SDK
