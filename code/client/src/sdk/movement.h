#pragma once

#include "call.h"
#include "types.h"

namespace AvatarMP::SDK {
    // agent+0x388: the agent's movement component (server: the path follower). While a move request
    // runs, the follower puts the agent back on its own pose (+0x248 position, +0x254 heading) every
    // tick (docs/re/player_state.md 0, docs/re/locomotion.md).
    class C_MovementComponent {
      public:
        void SetFollowerPose(const Vec3 &position) {
            m_followerPosition = position;
        }
        void SetFollowerHeading(float heading) {
            m_fFollowerHeading = heading;
        }
        // vf+0xC8: (component, position, heading) places the agent at once (server).
        void Teleport(const float *position, float heading) {
            Call<void(uintptr_t, const float *, float)>(VirtualAt(this, 0xC8), AddressOf(this), position, heading);
        }
        // vf+0x158: (component, out) the movement's current values (retarget's reads).
        uintptr_t VirtualReadState() const {
            return VirtualAt(this, 0x158);
        }

      private:
        void *m_pVftable;                // 0x00 - 0x08
        std::byte m_opaque0008[0x240];   // 0x08 - 0x248
        Vec3 m_followerPosition;         // 0x248 - 0x254
        float m_fFollowerHeading;        // 0x254 - 0x258

        static void AssertLayout() {
            static_assert(offsetof(C_MovementComponent, m_followerPosition) == 0x248);
            static_assert(offsetof(C_MovementComponent, m_fFollowerHeading) == 0x254);
        }
    };
    static_assert(sizeof(C_MovementComponent) == 0x258); // the known prefix
} // namespace AvatarMP::SDK
