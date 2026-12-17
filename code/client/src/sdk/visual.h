#pragma once

#include "types.h"

namespace AvatarMP::SDK {
    // agent+0xA80: a client agent's visual rebuild in flight (ctor 0x1436A8210, 0xA0 bytes;
    // docs/re/visual_swap.md 1.2).
    class C_VisualJob {
      public:
        enum State : uint8_t { New = 0, Queued = 1, Running = 2, Applied = 3, Failed = 4 };
        uint8_t GetState() const {
            return m_nState;
        }
        bool KeepsAnimation() const {
            return m_bKeepAnimation != 0;
        }

      private:
        void *m_pVftable;              // 0x00 - 0x08
        std::byte m_opaque0008[0x18];  // 0x08 - 0x20
        uint8_t m_nState;              // 0x20 - 0x21
        std::byte m_opaque0021[0x7A];  // 0x21 - 0x9B
        uint8_t m_bKeepAnimation;      // 0x9B - 0x9C the request was 1 (parts only)
        std::byte m_opaque009C[0x4];   // 0x9C - 0xA0

        static void AssertLayout() {
            static_assert(offsetof(C_VisualJob, m_nState) == 0x20);
            static_assert(offsetof(C_VisualJob, m_bKeepAnimation) == 0x9B);
        }
    };
    static_assert(sizeof(C_VisualJob) == 0xA0);
} // namespace AvatarMP::SDK
