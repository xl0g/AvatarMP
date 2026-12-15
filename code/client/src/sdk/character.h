#pragma once

#include "types.h"

namespace AvatarMP::SDK {
    // character state +0x40: the physics component; +0xA8 the physics character of the local
    // player (vtable SDK::Addresses().PhysicsCharacter_Vtable), null on remote replicas.
    class C_PhysicsComponent {
      public:
        uintptr_t GetCharacter() const {
            return m_pCharacter;
        }

      private:
        void *m_pVftable;                   // 0x00 - 0x08
        std::byte m_opaque0008[0xA0];       // 0x08 - 0xA8
        uintptr_t m_pCharacter;             // 0xA8 - 0xB0 TODO: type the physics character

        static void AssertLayout() {
            static_assert(offsetof(C_PhysicsComponent, m_pCharacter) == 0xA8);
        }
    };

    // character state +0x4F8: the drawn pose (double-buffered: the matrices pointer changes each
    // frame), its sector at +0x74.
    class C_Pose {
      public:
        const Matrix44 *GetMatrices() const {
            return m_pMatrices;
        }
        uint32_t GetCount() const {
            return m_nCount;
        }
        int16_t GetSector(int axis) const {
            return m_sector[axis];
        }

      private:
        const Matrix44 *m_pMatrices;     // 0x00 - 0x08 model space, one per bone
        uint32_t m_nCount;               // 0x08 - 0x0C
        std::byte m_opaque000C[0x68];    // 0x0C - 0x74
        int16_t m_sector[3];             // 0x74 - 0x7A in sector units (SDK::Addresses().SectorScale)

        static void AssertLayout() {
            static_assert(offsetof(C_Pose, m_nCount) == 0x8);
            static_assert(offsetof(C_Pose, m_sector) == 0x74);
        }
    };

    // agent+0x1A8: the character/locomotion state (getter 0x14377A3A0 = mov rax,[rcx+1A8h]).
    // docs/re/play_as_human.md 11, docs/re/locomotion.md.
    class C_CharacterState {
      public:
        uintptr_t GetAnimation() const {
            return m_pAnimation;
        }
        C_PhysicsComponent *GetPhysics() const {
            return m_pPhysics;
        }
        uintptr_t GetVariableHolder() const {
            return m_pVariableHolder;
        }
        int32_t GetStance() const {
            return m_nStance;
        }
        void SetStance(int32_t stance) {
            m_nStance = stance;
        }
        C_Pose *GetPose() const {
            return m_pPose;
        }
        uintptr_t GetAnimationManager() const {
            return m_pAnimationManager;
        }

      private:
        void *m_pVftable;                     // 0x00 - 0x08
        std::byte m_opaque0008[0x20];         // 0x08 - 0x28
        uintptr_t m_pAnimation;               // 0x28 - 0x30 the animation side (matrix sync target) TODO: type
        std::byte m_opaque0030[0x10];         // 0x30 - 0x40
        C_PhysicsComponent *m_pPhysics;       // 0x40 - 0x48
        std::byte m_opaque0048[0x90];         // 0x48 - 0xD8
        uintptr_t m_pVariableHolder;          // 0xD8 - 0xE0 animation variables at *(+0x10) TODO: type
        std::byte m_opaque00E0[0x18];         // 0xE0 - 0xF8
        int32_t m_nStance;                    // 0xF8 - 0xFC 2 crouched
        std::byte m_opaque00FC[0x3FC];        // 0xFC - 0x4F8
        C_Pose *m_pPose;                      // 0x4F8 - 0x500 the drawn pose
        std::byte m_opaque0500[0x8];          // 0x500 - 0x508
        uintptr_t m_pAnimationManager;        // 0x508 - 0x510 NPC animation variables (+0x18) TODO: type

        static void AssertLayout() {
            static_assert(offsetof(C_CharacterState, m_pAnimation) == 0x28);
            static_assert(offsetof(C_CharacterState, m_pPhysics) == 0x40);
            static_assert(offsetof(C_CharacterState, m_pVariableHolder) == 0xD8);
            static_assert(offsetof(C_CharacterState, m_nStance) == 0xF8);
            static_assert(offsetof(C_CharacterState, m_pPose) == 0x4F8);
            static_assert(offsetof(C_CharacterState, m_pAnimationManager) == 0x508);
        }
    };
    static_assert(sizeof(C_CharacterState) == 0x510); // the known prefix
} // namespace AvatarMP::SDK
