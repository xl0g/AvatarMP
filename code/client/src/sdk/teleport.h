#pragma once

#include "call.h"
#include "types.h"

namespace AvatarMP::SDK {
    // TeleportRequest (0x50 bytes, docs/re/world.md 2b).
    struct S_TeleportRequest {
        Vec3 position;              // 0x00 - 0x0C destination
        std::byte opaque0C[0x1C];   // 0x0C - 0x28 delay 0: straight to state 2
        int32_t kind;               // 0x28 - 0x2C 1 as Script:AgentTeleport passes
        std::byte opaque2C[0x4];    // 0x2C - 0x30
        float heading;              // 0x30 - 0x34
        std::byte opaque34[0x8];    // 0x34 - 0x3C
        uint8_t overrideRunning;    // 0x3C - 0x3D replaces a running one
        std::byte opaque3D[0xB];    // 0x3D - 0x48
        int64_t startTime;          // 0x48 - 0x50 the server timer (ms)
    };
    static_assert(offsetof(S_TeleportRequest, kind) == 0x28);
    static_assert(offsetof(S_TeleportRequest, heading) == 0x30);
    static_assert(offsetof(S_TeleportRequest, overrideRunning) == 0x3C);
    static_assert(offsetof(S_TeleportRequest, startTime) == 0x48);
    static_assert(sizeof(S_TeleportRequest) == 0x50);

    // agent+0x6A8: the teleport controller (docs/re/teleport_controller.md). The player agent's has
    // the vtable SDK::Addresses().TeleportController_PlayerVtable. Its state +0xC8 waits at 5 for the
    // client's acknowledgement (+0xD4).
    class C_TeleportController {
      public:
        int32_t GetState() const {
            return m_nState;
        }
        void SetState(int32_t state) {
            m_nState = state;
        }
        int32_t GetWait() const {
            return m_nWait;
        }
        bool IsDone() const {
            return m_bDone != 0;
        }
        bool IsInstant() const {
            return m_bInstant != 0;
        }
        // Read by state 2 only; the game never clears it.
        void SetInstant(uint8_t value) {
            m_bInstant = value;
        }
        const Vec3 &GetTarget() const {
            return m_target;
        }
        // vf+0x28: Request(tp, const TeleportRequest *) -> accepted.
        bool Request(const S_TeleportRequest *request) {
            return Call<bool(uintptr_t, const S_TeleportRequest *)>(VirtualAt(this, 0x28), AddressOf(this), request);
        }
        // vf+0x38: places the agent at the target.
        void Apply() {
            Call<void(uintptr_t)>(VirtualAt(this, 0x38), AddressOf(this));
        }
        // vf+0x40: finish (events, listeners).
        void Finish() {
            Call<void(uintptr_t)>(VirtualAt(this, 0x40), AddressOf(this));
        }

      private:
        void *m_pVftable;               // 0x00 - 0x08
        std::byte m_opaque0008[0x70];   // 0x08 - 0x78
        Vec3 m_target;                  // 0x78 - 0x84
        std::byte m_opaque0084[0x44];   // 0x84 - 0xC8
        int32_t m_nState;               // 0xC8 - 0xCC
        std::byte m_opaque00CC[0x4];    // 0xCC - 0xD0
        int32_t m_nWait;                // 0xD0 - 0xD4
        uint8_t m_bDone;                // 0xD4 - 0xD5 the client's acknowledgement
        uint8_t m_bInstant;             // 0xD5 - 0xD6

        static void AssertLayout() {
            static_assert(offsetof(C_TeleportController, m_target) == 0x78);
            static_assert(offsetof(C_TeleportController, m_nState) == 0xC8);
            static_assert(offsetof(C_TeleportController, m_nWait) == 0xD0);
            static_assert(offsetof(C_TeleportController, m_bDone) == 0xD4);
            static_assert(offsetof(C_TeleportController, m_bInstant) == 0xD5);
        }
    };
    static_assert(sizeof(C_TeleportController) == 0xD8); // the known prefix
} // namespace AvatarMP::SDK
