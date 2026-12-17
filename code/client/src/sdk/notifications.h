#pragma once

#include "types.h"

// The game's client notifications (docs/re/hud_popups.md 1): popups such as "recipe learned", item
// pickups or skill points are entries of one manager, each type with data settings.
namespace AvatarMP::SDK {
    // A notification type's settings (myNotificationSettings; serializer 0x143B788E0).
    class C_NotificationSettings {
      public:
        bool IsEnabled() const {
            return m_bEnabled != 0;
        }
        // The game deletes a notification of a type that is not enabled before queuing it.
        void SetEnabled(bool enabled) {
            m_bEnabled = enabled ? 1 : 0;
        }

      private:
        void *m_pVftable;              // 0x00 - 0x08
        float m_fDisplayDelay;         // 0x08 - 0x0C
        float m_fDisplayDuration;      // 0x0C - 0x10
        uint8_t m_bEnabled;            // 0x10 - 0x11 myIsEnabled
        std::byte m_opaque0011[0x3];   // 0x11 - 0x14
        int32_t m_nShortcutType;       // 0x14 - 0x18
        uint32_t m_nPriority;          // 0x18 - 0x1C
        std::byte m_opaque001C[0x4];   // 0x1C - 0x20

        static void AssertLayout() {
            static_assert(offsetof(C_NotificationSettings, m_bEnabled) == 0x10);
            static_assert(offsetof(C_NotificationSettings, m_nPriority) == 0x18);
        }
    };
    static_assert(sizeof(C_NotificationSettings) == 0x20); // the default class; some types are larger

    struct S_NotificationSettingsList {
        C_NotificationSettings **items; // 0x00 - 0x08 by type
        uint32_t count;                 // 0x08 - 0x0C
        uint32_t capacity;              // 0x0C - 0x10
    };
    static_assert(sizeof(S_NotificationSettingsList) == 0x10);

    // Client world +0x5F8 (ctor 0x143999790).
    class C_NotificationManager {
      public:
        enum Bucket { Event = 0, Critical = 1, Log = 2, kBuckets = 3 };
        C_NotificationSettings *GetSettings(int bucket, uint32_t type) const {
            const S_NotificationSettingsList &list = m_settings[bucket];
            return type < list.count ? list.items[type] : nullptr;
        }

      private:
        std::byte m_opaque0000[0x78];                  // 0x00 - 0x78 the notifications by bucket
        S_NotificationSettingsList m_settings[3];       // 0x78 - 0xA8 per type, by bucket

        static void AssertLayout() {
            static_assert(offsetof(C_NotificationManager, m_settings) == 0x78);
        }
    };
} // namespace AvatarMP::SDK
