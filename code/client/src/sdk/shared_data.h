#pragma once

#include "emote.h"
#include "npc_config.h"
#include "types.h"

namespace AvatarMP::SDK {
    // The realm's shared constant data (*ClientRealm / *ServerRealm; docs/re/npc_activities.md 2a): the
    // game's databases, loaded with the world.
    class C_SharedData {
      public:
        C_NpcConfigDatabase *GetNpcConfigs() const {
            return m_pNpcConfigs;
        }
        C_EmoteDatabase *GetEmotes() const {
            return m_pEmotes;
        }

      private:
        std::byte m_opaque0000[0x98];        // 0x00 - 0x98
        C_NpcConfigDatabase *m_pNpcConfigs;  // 0x98 - 0xA0
        std::byte m_opaque00A0[0x2C8];       // 0xA0 - 0x368
        C_EmoteDatabase *m_pEmotes;          // 0x368 - 0x370

        static void AssertLayout() {
            static_assert(offsetof(C_SharedData, m_pNpcConfigs) == 0x98);
            static_assert(offsetof(C_SharedData, m_pEmotes) == 0x368);
        }
    };
} // namespace AvatarMP::SDK
