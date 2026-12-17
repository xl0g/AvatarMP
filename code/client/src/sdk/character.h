#pragma once

#include "types.h"

#include <cstring>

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

    // character state +0x48 (flying) / +0x50 (on the ground): the riding state (docs/re/mounts.md).
    class C_RidingState {
      public:
        uint8_t GetRiding() const {
            return m_bRiding;
        }
        void SetRiding(uint8_t value) {
            m_bRiding = value;
        }
        // The mount part, 0x50 bytes from +0x80 (m_mountHead and m_mountMatrix; the riding block's).
        std::byte *GetMountPart() {
            return m_mountHead;
        }
        const Matrix44 &GetMountMatrix() const {
            return m_mountMatrix;
        }
        void SetMountMatrix(const Matrix44 &matrix) {
            m_mountMatrix = matrix;
        }

      private:
        std::byte m_opaque0000[0x4];     // 0x00 - 0x04
        uint8_t m_bRiding;               // 0x04 - 0x05
        std::byte m_opaque0005[0x7B];    // 0x05 - 0x80
        std::byte m_mountHead[0x10];     // 0x80 - 0x90
        Matrix44 m_mountMatrix;          // 0x90 - 0xD0 the mount's entity matrix (row 3, +0xC0: where the context puts it)

        static void AssertLayout() {
            static_assert(offsetof(C_RidingState, m_bRiding) == 0x4);
            static_assert(offsetof(C_RidingState, m_mountHead) == 0x80);
            static_assert(offsetof(C_RidingState, m_mountMatrix) == 0x90);
        }
    };
    static_assert(sizeof(C_RidingState) == 0xD0); // the known prefix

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
        // The riding state of a mount type: 0 flying (ikran), else on the ground (direhorse).
        C_RidingState *GetRidingState(int type) const {
            return type == 0 ? m_pFlyingRide : m_pGroundRide;
        }
        uintptr_t GetVariableHolder() const {
            return m_pVariableHolder;
        }
        int32_t GetStance() const {
            return m_nStance;
        }
        // Set from the NPC's motion plan segments (docs/re/human_stutter.md 2): while set, the agent's
        // update moves/turns it by its own root motion after any placement.
        bool DrivesRootMotion() const {
            return m_bDriveTranslation || m_bDriveRotation;
        }
        void ClearRootMotionDrive() {
            m_bDriveTranslation = false;
            m_bDriveRotation    = false;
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
        C_RidingState *m_pFlyingRide;         // 0x48 - 0x50
        C_RidingState *m_pGroundRide;         // 0x50 - 0x58
        std::byte m_opaque0058[0x80];         // 0x58 - 0xD8
        uintptr_t m_pVariableHolder;          // 0xD8 - 0xE0 animation variables at *(+0x10) TODO: type
        std::byte m_opaque00E0[0x18];         // 0xE0 - 0xF8
        int32_t m_nStance;                    // 0xF8 - 0xFC 2 crouched
        std::byte m_opaque00FC[0x2BC];        // 0xFC - 0x3B8
        bool m_bDriveTranslation;             // 0x3B8 - 0x3B9 the NPC's root motion moves it (plan segment)
        bool m_bDriveRotation;                // 0x3B9 - 0x3BA the NPC's root motion turns it
        std::byte m_opaque03BA[0x13E];        // 0x3BA - 0x4F8
        C_Pose *m_pPose;                      // 0x4F8 - 0x500 the drawn pose
        std::byte m_opaque0500[0x8];          // 0x500 - 0x508
        uintptr_t m_pAnimationManager;        // 0x508 - 0x510 NPC animation variables (+0x18) TODO: type

        static void AssertLayout() {
            static_assert(offsetof(C_CharacterState, m_pAnimation) == 0x28);
            static_assert(offsetof(C_CharacterState, m_pPhysics) == 0x40);
            static_assert(offsetof(C_CharacterState, m_pFlyingRide) == 0x48);
            static_assert(offsetof(C_CharacterState, m_pGroundRide) == 0x50);
            static_assert(offsetof(C_CharacterState, m_pVariableHolder) == 0xD8);
            static_assert(offsetof(C_CharacterState, m_nStance) == 0xF8);
            static_assert(offsetof(C_CharacterState, m_bDriveTranslation) == 0x3B8);
            static_assert(offsetof(C_CharacterState, m_bDriveRotation) == 0x3B9);
            static_assert(offsetof(C_CharacterState, m_pPose) == 0x4F8);
            static_assert(offsetof(C_CharacterState, m_pAnimationManager) == 0x508);
        }
    };
    static_assert(sizeof(C_CharacterState) == 0x510); // the known prefix
} // namespace AvatarMP::SDK
