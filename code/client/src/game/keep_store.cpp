#include <utils/safe_win32.h>

#include "keep_store.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>

namespace AvatarMP::Game::Keep {
    namespace {
        constexpr const char *kVariable = "AVATARMP_GAME_KEEP";
        constexpr uint32_t kMagic       = 0x4B505641; // "AVPK"
        constexpr uint32_t kCapacity    = 64;

        struct Block {
            uint32_t magic;
            uint32_t capacity;
            std::atomic<uint64_t> values[kCapacity];
        };
        static_assert(static_cast<uint32_t>(Slot::Count) <= kCapacity);

        Block *TheBlock() {
            static Block *block = [] {
                char text[32] {};
                if (GetEnvironmentVariableA(kVariable, text, sizeof(text))) {
                    auto *found = reinterpret_cast<Block *>(std::strtoull(text, nullptr, 16));
                    if (found && found->magic == kMagic && found->capacity == kCapacity) {
                        return found;
                    }
                }
                auto *made = static_cast<Block *>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Block)));
                if (made) {
                    made->magic    = kMagic;
                    made->capacity = kCapacity;
                    std::snprintf(text, sizeof(text), "%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(made)));
                    SetEnvironmentVariableA(kVariable, text);
                }
                return made;
            }();
            return block;
        }
    } // namespace

    uint64_t Get(Slot slot) {
        Block *block = TheBlock();
        return block ? block->values[static_cast<uint32_t>(slot)].load() : 0;
    }

    void Set(Slot slot, uint64_t value) {
        if (Block *block = TheBlock()) {
            block->values[static_cast<uint32_t>(slot)].store(value);
        }
    }
} // namespace AvatarMP::Game::Keep
