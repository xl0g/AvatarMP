#pragma once

#include "components.h"
#include "types.h"

namespace AvatarMP::SDK {
    // An NPC config of the config database (docs/re/human_clothes_catalog.md 1.1, spawn.md 2).
    class C_NpcConfig {
      public:
        const char *GetRig() const {
            return m_rig.Data();
        }
        // The NPC graph its looks are drawn from (empty: a fixed visual).
        const char *GetLookGraph() const {
            return m_lookGraph.Data();
        }
        const char *GetMetrics() const {
            return m_pMetrics;
        }
        bool HasFixedVisual() const {
            return m_bFixedVisual != 0;
        }
        const char *GetName() const {
            return m_name.Data();
        }

      private:
        std::byte m_opaque0000[0xF8];   // 0x00 - 0xF8
        EngineString m_rig;             // 0xF8 - 0x108
        EngineString m_lookGraph;       // 0x108 - 0x118 blue/graph objects/gear/..._npc.mgraphobject
        float m_criteria[16];           // 0x118 - 0x158 the criteria distribution
        std::byte m_opaque0158[0x48];   // 0x158 - 0x1A0
        const char *m_pMetrics;         // 0x1A0 - 0x1A8 metrics_human / metrics_navi
        uint8_t m_bFixedVisual;         // 0x1A8 - 0x1A9 the rig only, no NPC graph
        uint8_t m_bRigFromType;         // 0x1A9 - 0x1AA
        std::byte m_opaque01AA[0x1CE];  // 0x1AA - 0x378
        EngineString m_name;            // 0x378 - 0x388

        static void AssertLayout() {
            static_assert(offsetof(C_NpcConfig, m_rig) == 0xF8);
            static_assert(offsetof(C_NpcConfig, m_lookGraph) == 0x108);
            static_assert(offsetof(C_NpcConfig, m_criteria) == 0x118);
            static_assert(offsetof(C_NpcConfig, m_pMetrics) == 0x1A0);
            static_assert(offsetof(C_NpcConfig, m_bFixedVisual) == 0x1A8);
            static_assert(offsetof(C_NpcConfig, m_name) == 0x378);
        }
    };

    struct S_NpcConfigItem {
        Guid guid;             // 0x00 - 0x10
        C_NpcConfig *pConfig;  // 0x10 - 0x18
    };
    static_assert(sizeof(S_NpcConfigItem) == 0x18);

    // The NPC config database: a GUID map walked as its item array.
    class C_NpcConfigDatabase {
      public:
        uint32_t GetCount() const {
            return m_nCount;
        }
        const S_NpcConfigItem &GetItem(uint32_t i) const {
            return m_pItems[i];
        }

      private:
        std::byte m_opaque0000[0x10];  // 0x00 - 0x10
        S_NpcConfigItem *m_pItems;     // 0x10 - 0x18
        uint32_t m_nCount;             // 0x18 - 0x1C

        static void AssertLayout() {
            static_assert(offsetof(C_NpcConfigDatabase, m_pItems) == 0x10);
            static_assert(offsetof(C_NpcConfigDatabase, m_nCount) == 0x18);
        }
    };
} // namespace AvatarMP::SDK
