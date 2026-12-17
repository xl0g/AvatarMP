#pragma once

#include "types.h"

// Map references: everything the world map and the compass show (docs/re/map_markers.md).
namespace AvatarMP::SDK {
    // A ref-counted handle: +0x28 the object it holds (or null once the object is gone).
    class C_ObjectHandle {
      public:
        uintptr_t GetObject() const {
            return m_pObject;
        }

      private:
        std::byte m_opaque0000[0x28]; // 0x00 - 0x28
        uintptr_t m_pObject;          // 0x28 - 0x30

        static void AssertLayout() {
            static_assert(offsetof(C_ObjectHandle, m_pObject) == 0x28);
        }
    };

    // A map reference (base constructor 0x141ABF130, 0x90 bytes); "Player" (type 3) goes on to 0xB8.
    class C_MapReference {
      public:
        const Guid &GetUid() const {
            return m_uid;
        }
        C_ObjectHandle *GetEntityHandle() const {
            return m_pEntityHandle;
        }
        const Vec3 &GetPosition() const {
            return m_position;
        }
        // "Player" only
        const Guid &GetPlayerId() const {
            return m_playerId;
        }
        C_ObjectHandle *GetAttachedAgent() const {
            return m_pAttachedAgent;
        }

      private:
        void *m_pVftable;                 // 0x00 - 0x08
        Guid m_uid;                       // 0x08 - 0x18
        C_ObjectHandle *m_pHandle;        // 0x18 - 0x20 its own handle, set by Register
        C_ObjectHandle *m_pEntityHandle;  // 0x20 - 0x28
        std::byte m_opaque0028[0x30];     // 0x28 - 0x58 name
        uintptr_t m_pWorld;               // 0x58 - 0x60 set when the manager commits it
        Vec3 m_position;                  // 0x60 - 0x6C absolute world
        std::byte m_opaque006C[0x24];     // 0x6C - 0x90
        Guid m_playerId;                  // 0x90 - 0xA0 Player: agent+0x548
        Guid m_secondId;                  // 0xA0 - 0xB0 Player: agent+0x598
        C_ObjectHandle *m_pAttachedAgent; // 0xB0 - 0xB8 Player: resolved at commit

        static void AssertLayout() {
            static_assert(offsetof(C_MapReference, m_pEntityHandle) == 0x20);
            static_assert(offsetof(C_MapReference, m_pWorld) == 0x58);
            static_assert(offsetof(C_MapReference, m_position) == 0x60);
            static_assert(offsetof(C_MapReference, m_playerId) == 0x90);
            static_assert(offsetof(C_MapReference, m_pAttachedAgent) == 0xB0);
        }
    };
    static_assert(sizeof(C_MapReference) == 0xB8);

    // One type's references in the manager.
    struct S_MapReferenceList {
        C_ObjectHandle **items; // 0x00 - 0x08
        uint32_t count;         // 0x08 - 0x0C
        uint32_t capacity;      // 0x0C - 0x10
    };
    static_assert(sizeof(S_MapReferenceList) == 0x10);

    // The client world's map reference manager (client world +0x200).
    class C_MapReferenceManager {
      public:
        static constexpr int kTypes = 22;
        const S_MapReferenceList &GetList(int type) const {
            return m_pLists[type];
        }
        bool IsReady() const {
            return m_bReady != 0;
        }

      private:
        void *m_pVftable;                 // 0x00 - 0x08
        std::byte m_opaque0008[0x10];     // 0x08 - 0x18
        S_MapReferenceList *m_pLists;     // 0x18 - 0x20 by type
        std::byte m_opaque0020[0x19C];    // 0x20 - 0x1BC
        uint8_t m_bReady;                 // 0x1BC - 0x1BD

        static void AssertLayout() {
            static_assert(offsetof(C_MapReferenceManager, m_pLists) == 0x18);
            static_assert(offsetof(C_MapReferenceManager, m_bReady) == 0x1BC);
        }
    };
} // namespace AvatarMP::SDK
