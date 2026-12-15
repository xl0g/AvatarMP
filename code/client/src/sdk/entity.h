#pragma once

#include "types.h"

namespace AvatarMP::SDK {
    class C_Agent;

    // agent+0x28: the entity (both realms); also what a spawn record's handle points at.
    class C_Entity {
      public:
        const Guid &GetGuid() const {
            return m_guid;
        }
        C_Agent *GetAgent() const {
            return m_pAgent;
        }

      private:
        void *m_pVftable;              // 0x00 - 0x08
        std::byte m_opaque0008[0x10];  // 0x08 - 0x18
        Guid m_guid;                   // 0x18 - 0x28
        C_Agent *m_pAgent;             // 0x28 - 0x30

        static void AssertLayout() {
            static_assert(offsetof(C_Entity, m_guid) == 0x18);
            static_assert(offsetof(C_Entity, m_pAgent) == 0x28);
        }
    };
    static_assert(sizeof(C_Entity) == 0x30); // the known prefix
} // namespace AvatarMP::SDK
