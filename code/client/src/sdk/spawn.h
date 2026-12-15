#pragma once

#include "entity.h"
#include "types.h"

// The server's population (docs/re/spawn.md).
namespace AvatarMP::SDK {
    // world+0x328: the spawn manager; +0x48 the world it belongs to.
    class C_SpawnManager {
      public:
        uintptr_t GetWorld() const {
            return m_pWorld;
        }

      private:
        void *m_pVftable;             // 0x00 - 0x08
        std::byte m_opaque0008[0x40]; // 0x08 - 0x48
        uintptr_t m_pWorld;           // 0x48 - 0x50 the server world TODO: type

        static void AssertLayout() {
            static_assert(offsetof(C_SpawnManager, m_pWorld) == 0x48);
        }
    };

    // What SpawnNPC returns (vtable SDK::Addresses().SpawnRecord_Vtable).
    class C_SpawnRecord {
      public:
        C_Entity *GetHandle() const {
            return m_pHandle;
        }
        const Guid &GetGroup() const {
            return m_group;
        }
        uintptr_t GetOrder() const {
            return m_pOrder;
        }
        void SetNavLayer(int32_t layer) {
            m_nNavLayer = layer;
        }

      private:
        void *m_pVftable;             // 0x00 - 0x08
        C_Entity *m_pHandle;          // 0x08 - 0x10 the agent's handle (+0x28 the agent)
        std::byte m_opaque0010[0x40]; // 0x10 - 0x50
        Guid m_group;                 // 0x50 - 0x60 the spawn group (despawn key)
        uintptr_t m_pOrder;           // 0x60 - 0x68 the running order, null when idle TODO: type
        std::byte m_opaque0068[0x90]; // 0x68 - 0xF8
        int32_t m_nNavLayer;          // 0xF8 - 0xFC read by the move order (0 ground, 1 flying)

        static void AssertLayout() {
            static_assert(offsetof(C_SpawnRecord, m_pHandle) == 0x8);
            static_assert(offsetof(C_SpawnRecord, m_group) == 0x50);
            static_assert(offsetof(C_SpawnRecord, m_pOrder) == 0x60);
            static_assert(offsetof(C_SpawnRecord, m_nNavLayer) == 0xF8);
        }
    };
    static_assert(sizeof(C_SpawnRecord) == 0x100); // the known prefix
} // namespace AvatarMP::SDK
