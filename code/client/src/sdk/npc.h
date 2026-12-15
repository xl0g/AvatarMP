#pragma once

#include "call.h"
#include "types.h"

namespace AvatarMP::SDK {
    // npc+0x370 (embedded): the NPC's nav query; its layer at +0x2438 (0 ground, 1 flying).
    class C_NavQuery {
      public:
        // vf+0x30: (navq, out navPos {x, y, z, navA, navB}, position, navType, 0, 0, null) -> on mesh.
        bool Project(void *out, const float *position, uint64_t navType) {
            return Call<bool(uintptr_t, void *, const float *, uint64_t, int, int, void *)>(VirtualAt(this, 0x30), AddressOf(this), out, position, navType, 0, 0, nullptr);
        }

      private:
        void *m_pVftable; // 0x00 - 0x08
    };

    // agent+0x690 (server): the NPC object, its config holder (docs/re/spawn.md, locomotion.md).
    class C_Npc {
      public:
        uintptr_t GetConfig() const {
            return m_pConfig;
        }
        C_NavQuery *GetNavQuery() {
            return &m_navQuery;
        }
        uintptr_t GetMovement() const {
            return m_pMovement;
        }
        uintptr_t GetPerception() const {
            return m_pPerception;
        }
        uintptr_t GetActions() const {
            return m_pActions;
        }

      private:
        void *m_pVftable;                // 0x00 - 0x08
        std::byte m_opaque0008[0x18];    // 0x08 - 0x20
        uintptr_t m_pConfig;             // 0x20 - 0x28 the NPC config (name at +0x378, faction +0x1554) TODO: type
        std::byte m_opaque0028[0x348];   // 0x28 - 0x370
        C_NavQuery m_navQuery;           // 0x370 - 0x378
        std::byte m_opaque0378[0x2480];  // 0x378 - 0x27F8
        uintptr_t m_pMovement;           // 0x27F8 - 0x2800 the NPC movement (move requests) TODO: type
        std::byte m_opaque2800[0x48];    // 0x2800 - 0x2848
        uintptr_t m_pPerception;         // 0x2848 - 0x2850 +0x58 enabled TODO: type
        std::byte m_opaque2850[0x40];    // 0x2850 - 0x2890
        uintptr_t m_pActions;            // 0x2890 - 0x2898 the action stack TODO: type

        static void AssertLayout() {
            static_assert(offsetof(C_Npc, m_pConfig) == 0x20);
            static_assert(offsetof(C_Npc, m_navQuery) == 0x370);
            static_assert(offsetof(C_Npc, m_pMovement) == 0x27F8);
            static_assert(offsetof(C_Npc, m_pPerception) == 0x2848);
            static_assert(offsetof(C_Npc, m_pActions) == 0x2890);
        }
    };
    static_assert(sizeof(C_Npc) == 0x2898); // the known prefix
} // namespace AvatarMP::SDK
