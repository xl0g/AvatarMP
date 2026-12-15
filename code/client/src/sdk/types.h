#pragma once

#include <cstddef>
#include <cstdint>

// SDK-wide primitives (CLAUDE.md "SDK"): the engine's small value types and the address helpers
// every typed class uses.
namespace AvatarMP::SDK {
    struct Vec3 {
        float x; // 0x00 - 0x04
        float y; // 0x04 - 0x08
        float z; // 0x08 - 0x0C
    };
    static_assert(sizeof(Vec3) == 0xC);

    // Row-major 4x4, rows = the axes then the position (the engine's entity and bone matrices).
    struct Matrix44 {
        float m[16]; // 0x00 - 0x40
    };
    static_assert(sizeof(Matrix44) == 0x40);

    // The engine's 128-bit GUID (entity ids, item types, factions).
    struct Guid {
        uint64_t low;  // 0x00 - 0x08
        uint64_t high; // 0x08 - 0x10
    };
    static_assert(sizeof(Guid) == 0x10);

    // The engine's growable array: {T *data; u32 count; u32 capacity} (not a std::vector).
    template <typename T>
    struct EngineArray {
        T *data;           // 0x00 - 0x08
        uint32_t count;    // 0x08 - 0x0C
        uint32_t capacity; // 0x0C - 0x10
    };
    static_assert(sizeof(EngineArray<void *>) == 0x10);

    // An object's address, 0 for null (never `ptr->Address()` on a pointer that may be null).
    inline uintptr_t AddressOf(const void *object) {
        return reinterpret_cast<uintptr_t>(object);
    }

    // The typed view of a game object at `address` (0 gives null).
    template <typename T>
    T *At(uintptr_t address) {
        return reinterpret_cast<T *>(address);
    }

    // The game executable's load address.
    uintptr_t GameBase();
} // namespace AvatarMP::SDK
