#pragma once

#include "components.h"
#include "types.h"

// The game's emotes (docs/re/emotes.md): a database of emotes, and one component per player agent
// that plays them and replicates the one playing.
namespace AvatarMP::SDK {
    // A value of a data-defined enum (BShared_...): the definition's value vtable, then the index.
    class EnumValue {
      public:
        uint32_t GetIndex() const {
            return m_nIndex;
        }

      private:
        void *m_pVftable;            // 0x00 - 0x08
        uint32_t m_nIndex;           // 0x08 - 0x0C
        std::byte m_opaque000C[0xC]; // 0x0C - 0x18

        static void AssertLayout() {
            static_assert(offsetof(EnumValue, m_nIndex) == 0x8);
        }
    };
    static_assert(sizeof(EnumValue) == 0x18);

    // One emote of the database.
    class C_EmoteEntry {
      public:
        uint32_t GetCategory() const {
            return m_category.GetIndex();
        }
        uint32_t GetAnimationType() const {
            return m_animationType.GetIndex();
        }
        bool UsesEmoteCamera() const {
            return m_nCamera == 1;
        }
        uint32_t GetCharacterKind(int i) const {
            return m_characterKinds[i];
        }
        const char *GetImage() const {
            return m_image.Data();
        }
        const char *GetInfo() const {
            return m_info.Data();
        }
        const char *GetName() const {
            return m_name.Data();
        }

      private:
        EnumValue m_category;          // 0x00 - 0x18 BShared_EmoteCategoryType
        EnumValue m_animationType;     // 0x18 - 0x30 BShared_EmoteAnimationType: what the graph plays
        int32_t m_nCamera;             // 0x30 - 0x34 1: the third-person emote camera
        std::byte m_opaque0034[0x14];  // 0x34 - 0x48 (+0x35..+0x3D "allowed while" flags)
        uint32_t m_characterKinds[3];  // 0x48 - 0x54 the agent+0x200 kinds it is for
        std::byte m_opaque0054[0x4];   // 0x54 - 0x58
        EngineString m_image;          // 0x58 - 0x68
        EngineString m_info;           // 0x68 - 0x78
        Guid m_nameId;                 // 0x78 - 0x88
        EngineString m_name;           // 0x88 - 0x98 localized name

        static void AssertLayout() {
            static_assert(offsetof(C_EmoteEntry, m_animationType) == 0x18);
            static_assert(offsetof(C_EmoteEntry, m_nCamera) == 0x30);
            static_assert(offsetof(C_EmoteEntry, m_characterKinds) == 0x48);
            static_assert(offsetof(C_EmoteEntry, m_image) == 0x58);
            static_assert(offsetof(C_EmoteEntry, m_info) == 0x68);
            static_assert(offsetof(C_EmoteEntry, m_name) == 0x88);
        }
    };
    static_assert(sizeof(C_EmoteEntry) == 0x98); // the known prefix

    struct S_EmoteItem {
        Guid guid;             // 0x00 - 0x10
        C_EmoteEntry *pEntry;  // 0x10 - 0x18
    };
    static_assert(sizeof(S_EmoteItem) == 0x18);

    // The emote database: a GUID hash map (lookup 0x140B224A0), walked as its item array.
    class C_EmoteDatabase {
      public:
        uint32_t GetCount() const {
            return m_bValid ? m_nCount : 0;
        }
        const S_EmoteItem &GetItem(uint32_t i) const {
            return m_pItems[i];
        }

      private:
        std::byte m_opaque0000[0x20]; // 0x00 - 0x20
        S_EmoteItem *m_pItems;        // 0x20 - 0x28
        uint32_t m_nCount;            // 0x28 - 0x2C
        uint32_t m_nBuckets;          // 0x2C - 0x30
        uint8_t m_bValid;             // 0x30 - 0x31

        static void AssertLayout() {
            static_assert(offsetof(C_EmoteDatabase, m_pItems) == 0x20);
            static_assert(offsetof(C_EmoteDatabase, m_nCount) == 0x28);
            static_assert(offsetof(C_EmoteDatabase, m_bValid) == 0x30);
        }
    };

    // The realm's shared constant data (*ClientRealm / *ServerRealm; docs/re/npc_activities.md 2a).
    class C_SharedData {
      public:
        C_EmoteDatabase *GetEmotes() const {
            return m_pEmotes;
        }

      private:
        std::byte m_opaque0000[0x368];  // 0x00 - 0x368
        C_EmoteDatabase *m_pEmotes;     // 0x368 - 0x370

        static void AssertLayout() {
            static_assert(offsetof(C_SharedData, m_pEmotes) == 0x368);
        }
    };

    // agent+0xE68: a player agent's emote component (EmoteBase; the local and the remote class share
    // this layout, the local one goes on past it).
    class C_EmoteComponent {
      public:
        bool IsPlaying() const {
            return m_nState != 0;
        }
        const Guid &GetCurrent() const {
            return m_current;
        }
        uint32_t GetOwnedCount() const {
            return m_nOwned;
        }
        bool IsLooping() const {
            return m_bLoop != 0;
        }

      private:
        void *m_pVftable;              // 0x00 - 0x08
        std::byte m_opaque0008[0x8];   // 0x08 - 0x10
        uintptr_t m_pAgent;            // 0x10 - 0x18
        uint32_t m_nState;             // 0x18 - 0x1C the pushed "Player Emotes" movement state (0 none)
        std::byte m_opaque001C[0x14];  // 0x1C - 0x30
        Guid m_current;                // 0x30 - 0x40 the emote playing (null: none)
        std::byte m_opaque0040[0x20];  // 0x40 - 0x60
        Guid *m_pOwned;                // 0x60 - 0x68 local: the owned emotes (the wheel)
        uint32_t m_nOwned;             // 0x68 - 0x6C local
        std::byte m_opaque006C[0x4E];  // 0x6C - 0xBA
        uint8_t m_bLoop;               // 0xBA - 0xBB local

        static void AssertLayout() {
            static_assert(offsetof(C_EmoteComponent, m_pAgent) == 0x10);
            static_assert(offsetof(C_EmoteComponent, m_nState) == 0x18);
            static_assert(offsetof(C_EmoteComponent, m_current) == 0x30);
            static_assert(offsetof(C_EmoteComponent, m_pOwned) == 0x60);
            static_assert(offsetof(C_EmoteComponent, m_nOwned) == 0x68);
            static_assert(offsetof(C_EmoteComponent, m_bLoop) == 0xBA);
        }
    };
} // namespace AvatarMP::SDK
