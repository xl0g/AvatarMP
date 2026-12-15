#pragma once

#include "entity.h"
#include "spawn.h"
#include "types.h"

// The riding link (docs/re/mounts.md, mounts_v2.md).
namespace AvatarMP::SDK {
    // An owned mount slot's handle: +0x28 the mount's spawn record.
    class C_MountHandle {
      public:
        C_SpawnRecord *GetRecord() const {
            return m_pRecord;
        }

      private:
        void *m_pVftable;             // 0x00 - 0x08
        std::byte m_opaque0008[0x20]; // 0x08 - 0x28
        C_SpawnRecord *m_pRecord;     // 0x28 - 0x30

        static void AssertLayout() {
            static_assert(offsetof(C_MountHandle, m_pRecord) == 0x28);
        }
    };

    // One owned mount (by type) in the mounting component, 0x50 bytes.
    struct S_OwnedMount {
        std::byte opaque00[0x10];  // 0x00 - 0x10
        C_MountHandle *handle;     // 0x10 - 0x18 the spawned mount, or null
        std::byte opaque18[0x18];  // 0x18 - 0x30
        uint32_t order;            // 0x30 - 0x34 its pending order id (0 none)
        std::byte opaque34[0x1C];  // 0x34 - 0x50
    };
    static_assert(offsetof(S_OwnedMount, handle) == 0x10);
    static_assert(offsetof(S_OwnedMount, order) == 0x30);
    static_assert(sizeof(S_OwnedMount) == 0x50);

    // agent+0x278: the mounting component (server MC = player component +0xB820). Each side names
    // its partner (replicated to the clients).
    class C_MountComponent {
      public:
        // The agent it belongs to (a server MC; a client MC does not point back).
        uintptr_t GetAgent() const {
            return m_pAgent;
        }
        const Guid &GetPartnerGuid() const {
            return m_partner;
        }
        void SetPartnerGuid(const Guid &guid) {
            m_partner = guid;
        }
        // The partner's handle (+0x28 its agent).
        C_Entity *GetPartner() const {
            return m_pPartner;
        }
        // The type ridden (0 ikran, 1 direhorse), -1 none.
        int32_t GetType() const {
            return m_nType;
        }
        // The type this agent is as a mount, -1 when it is not one (a rider).
        int32_t GetOwnType() const {
            return m_nOwnType;
        }
        C_SpawnManager *GetSpawnManager() const {
            return m_pSpawnManager;
        }
        S_OwnedMount *GetOwned(int type) {
            return &m_owned[type];
        }

      private:
        void *m_pVftable;                  // 0x00 - 0x08
        uintptr_t m_pAgent;                // 0x08 - 0x10
        std::byte m_opaque0010[0x8];       // 0x10 - 0x18
        Guid m_partner;                    // 0x18 - 0x28
        C_Entity *m_pPartner;              // 0x28 - 0x30
        int32_t m_nType;                   // 0x30 - 0x34
        int32_t m_nOwnType;                // 0x34 - 0x38
        std::byte m_opaque0038[0x1D8];     // 0x38 - 0x210
        C_SpawnManager *m_pSpawnManager;   // 0x210 - 0x218 its own spawn manager (null before the world)
        std::byte m_opaque0218[0x20];      // 0x218 - 0x238
        S_OwnedMount m_owned[2];           // 0x238 - 0x2D8 by type: 0 ikran, 1 direhorse

        static void AssertLayout() {
            static_assert(offsetof(C_MountComponent, m_pAgent) == 0x08);
            static_assert(offsetof(C_MountComponent, m_partner) == 0x18);
            static_assert(offsetof(C_MountComponent, m_pPartner) == 0x28);
            static_assert(offsetof(C_MountComponent, m_nType) == 0x30);
            static_assert(offsetof(C_MountComponent, m_nOwnType) == 0x34);
            static_assert(offsetof(C_MountComponent, m_pSpawnManager) == 0x210);
            static_assert(offsetof(C_MountComponent, m_owned) == 0x238);
        }
    };
    static_assert(sizeof(C_MountComponent) == 0x2D8); // the known prefix
} // namespace AvatarMP::SDK
