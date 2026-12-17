#pragma once

#include "map_reference.h"
#include "notifications.h"
#include "spawn.h"
#include "types.h"

namespace AvatarMP::SDK {
    // world+0x1F8: the area manager; the teleport's state 2 waits for its two lists to empty.
    class C_AreaManager {
      public:
        int32_t GetListACount() const {
            return m_nListA;
        }
        int32_t GetListBCount() const {
            return m_nListB;
        }

      private:
        void *m_pVftable;             // 0x00 - 0x08
        std::byte m_opaque0008[0xD0]; // 0x08 - 0xD8
        int32_t m_nListA;             // 0xD8 - 0xDC
        std::byte m_opaque00DC[0xC];  // 0xDC - 0xE8
        int32_t m_nListB;             // 0xE8 - 0xEC

        static void AssertLayout() {
            static_assert(offsetof(C_AreaManager, m_nListA) == 0xD8);
            static_assert(offsetof(C_AreaManager, m_nListB) == 0xE8);
        }
    };

    // A realm's world (agent vf+0x108). docs/re/spawn.md, docs/re/world_control.md.
    class C_World {
      public:
        C_AreaManager *GetAreaManager() const {
            return m_pAreaManager;
        }
        C_SpawnManager *GetSpawnManager() const {
            return m_pSpawnManager;
        }
        C_MapReferenceManager *GetMapReferences() const {
            return m_pMapReferences;
        }
        C_NotificationManager *GetNotifications() const {
            return m_pNotifications;
        }

      private:
        void *m_pVftable;                 // 0x00 - 0x08
        std::byte m_opaque0008[0x1F0];    // 0x08 - 0x1F8
        C_AreaManager *m_pAreaManager;    // 0x1F8 - 0x200
        C_MapReferenceManager *m_pMapReferences; // 0x200 - 0x208 client (docs/re/map_markers.md 1)
        std::byte m_opaque0208[0x120];    // 0x208 - 0x328
        C_SpawnManager *m_pSpawnManager;  // 0x328 - 0x330 server
        std::byte m_opaque0330[0x2C8];    // 0x330 - 0x5F8
        C_NotificationManager *m_pNotifications; // 0x5F8 - 0x600 client (docs/re/hud_popups.md 1.1)

        static void AssertLayout() {
            static_assert(offsetof(C_World, m_pAreaManager) == 0x1F8);
            static_assert(offsetof(C_World, m_pMapReferences) == 0x200);
            static_assert(offsetof(C_World, m_pSpawnManager) == 0x328);
            static_assert(offsetof(C_World, m_pNotifications) == 0x5F8);
        }
    };
} // namespace AvatarMP::SDK
