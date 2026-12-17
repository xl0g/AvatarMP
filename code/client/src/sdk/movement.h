#pragma once

#include "call.h"
#include "types.h"

namespace AvatarMP::SDK {
    class C_CharacterState;
    // agent+0x388: the agent's controller. Server agents: the movement component / path follower
    // (while a move request runs it puts the agent back on its own pose, +0x248 position, +0x254
    // heading, every tick: docs/re/player_state.md 0, docs/re/locomotion.md). Client agents: the
    // player/NPC controller (animation instance by vf+0x158, physics at +0x588).
    class C_AgentController {
      public:
        uintptr_t GetAgent() const {
            return m_pAgent;
        }
        void SetFollowerPose(const Vec3 &position) {
            m_followerPosition = position;
        }
        void SetFollowerHeading(float heading) {
            m_fFollowerHeading = heading;
        }
        // Client: the follower's physics (maps +0x80/+0x90, active key +0xA0). Another controller
        // kind (an NPC with an activity) holds something else here: check it looks like a pointer.
        // The active movement context (riding, on foot ...): its vtable names it.
        uintptr_t GetContext() const {
            return m_pContext;
        }
        uintptr_t GetPhysics() const {
            return m_pPhysics;
        }
        C_CharacterState *GetCharState() const {
            return m_pCharState;
        }
        // vf+0xC8 (server): places the agent at once.
        void Teleport(const float *position, float heading) {
            Call<void(uintptr_t, const float *, float)>(VirtualAt(this, 0xC8), AddressOf(this), position, heading);
        }
        // vf+0x158 (client): (controller, &scratch) -> the animation instance (as 0x143794420 gets it).
        uintptr_t GetAnimationInstance() {
            uint64_t scratch = 0;
            return Call<uintptr_t(uintptr_t, uint64_t *)>(VirtualAt(this, 0x158), AddressOf(this), &scratch);
        }

      private:
        void *m_pVftable;                // 0x00 - 0x08
        std::byte m_opaque0008[0x10];    // 0x08 - 0x18
        uintptr_t m_pAgent;              // 0x18 - 0x20 the C_Agent it drives
        std::byte m_opaque0020[0x1A0];   // 0x20 - 0x1C0
        uintptr_t m_pContext;            // 0x1C0 - 0x1C8 TODO: type
        std::byte m_opaque01C8[0x80];    // 0x1C8 - 0x248
        Vec3 m_followerPosition;         // 0x248 - 0x254 server
        float m_fFollowerHeading;        // 0x254 - 0x258 server
        std::byte m_opaque0258[0x328];   // 0x258 - 0x580
        C_CharacterState *m_pCharState;  // 0x580 - 0x588 client NPC controller (docs/re/human_stutter.md 1)
        uintptr_t m_pPhysics;            // 0x588 - 0x590 client TODO: type

        static void AssertLayout() {
            static_assert(offsetof(C_AgentController, m_pAgent) == 0x18);
            static_assert(offsetof(C_AgentController, m_pContext) == 0x1C0);
            static_assert(offsetof(C_AgentController, m_followerPosition) == 0x248);
            static_assert(offsetof(C_AgentController, m_fFollowerHeading) == 0x254);
            static_assert(offsetof(C_AgentController, m_pCharState) == 0x580);
            static_assert(offsetof(C_AgentController, m_pPhysics) == 0x588);
        }
    };
    static_assert(sizeof(C_AgentController) == 0x590); // the known prefix
} // namespace AvatarMP::SDK
