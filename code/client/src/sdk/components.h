#pragma once

#include "call.h"
#include "types.h"

// The agent's components this client reaches but whose layouts are not modeled yet: each is a typed
// handle (its vtable pointer only), so that what the agent holds is said by its type. Their inner
// offsets are still read at the call sites through SDK::AddressOf (TODO: model them here, one by
// one, as the code that uses them moves to the SDK).
namespace AvatarMP::SDK {
    // agent+0x1A0: +1 placing, +2 flying (replicated to the client), +0x18 measured speed.
    class C_AgentStatus {
      public:
        uint8_t IsFlying() const {
            return m_bFlying;
        }
        void SetPlacing(uint8_t value) {
            m_bPlacing = value;
        }
        void SetFlying(uint8_t value) {
            m_bFlying = value;
        }

      private:
        uint8_t m_n00;      // 0x00 - 0x01
        uint8_t m_bPlacing; // 0x01 - 0x02
        uint8_t m_bFlying;  // 0x02 - 0x03

        static void AssertLayout() {
            static_assert(offsetof(C_AgentStatus, m_bPlacing) == 0x1);
            static_assert(offsetof(C_AgentStatus, m_bFlying) == 0x2);
        }
    };

    class C_CustomizationComponent {
        void *m_pVftable; // 0x00 - 0x08
    };
    // Server inventory (vtable 0x14590B070): equipped item handle per slot at +0xA8 + slot * 8.
    class C_Inventory {
        void *m_pVftable; // 0x00 - 0x08
    };
    class C_AmmoComponent {
        void *m_pVftable; // 0x00 - 0x08
    };
    class C_WeaponsComponent {
        void *m_pVftable; // 0x00 - 0x08
    };
    // The riding link: rider/mount, owned mounts at +0x248 + slot * 0x50.
    class C_MountComponent {
        void *m_pVftable; // 0x00 - 0x08
    };
    // Its vf+0x20 places the hitbox bodies on the agent's matrix.
    class C_HitboxController {
        void *m_pVftable; // 0x00 - 0x08
    };
    class C_Faction {
        Guid m_guid; // 0x00 - 0x10
    };
    // The player extension: its vtable tells the local player from a remote one's replica.
    class C_PlayerExtension {
        void *m_pVftable; // 0x00 - 0x08
    };
    class C_HealthComponent {
        void *m_pVftable; // 0x00 - 0x08
    };
    class C_Wallet {
        void *m_pVftable; // 0x00 - 0x08
    };
    class C_Dresser {
        void *m_pVftable; // 0x00 - 0x08
    };
    // The engine's 16-byte string: inline characters, or a char * when its last byte is set.
    class EngineString {
      public:
        const char *Data() const {
            return m_inline[15] != 0 ? *reinterpret_cast<const char *const *>(m_inline) : m_inline;
        }

      private:
        char m_inline[0x10]; // 0x00 - 0x10
    };
    static_assert(sizeof(EngineString) == 0x10);

    // agent+0x850: embedded; its vf0 gives the skeleton holder.
    class C_SkeletonSource {
      public:
        // vf+0x00: the skeleton holder (SDK::Addresses().Skeleton_Of takes it), or 0.
        uintptr_t GetHolder() {
            return Call<uintptr_t(uintptr_t)>(VirtualAt(this, 0x0), AddressOf(this));
        }

      private:
        void *m_pVftable; // 0x00 - 0x08
    };
    static_assert(sizeof(C_SkeletonSource) == 0x8);

    // agent+0x9E0: the render holder; +0x08 the render component (+0x84 Na'vi body flags).
    class C_RenderHolder {
      public:
        uintptr_t GetRenderComponent() const {
            return m_pRenderComponent;
        }

      private:
        void *m_pVftable;             // 0x00 - 0x08
        uintptr_t m_pRenderComponent; // 0x08 - 0x10 TODO: type the render component

        static void AssertLayout() {
            static_assert(offsetof(C_RenderHolder, m_pRenderComponent) == 0x8);
        }
    };
} // namespace AvatarMP::SDK
