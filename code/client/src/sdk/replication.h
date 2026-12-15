#pragma once

#include "call.h"
#include "types.h"

// The game's per-entity replication (docs/re/native/replication.md).
namespace AvatarMP::SDK {
    // A state block type's descriptor (`*(game+0x99A12B0)` for on-foot, sdk/addresses.inl
    // BlockDescriptor_*): what the replication does with blocks of that id.
    class C_BlockDescriptor {
      public:
        uintptr_t GetFieldMetas() const {
            return m_pFieldMetas;
        }
        int32_t GetFieldCount() const {
            return m_nFieldCount;
        }
        uint32_t GetMinSendIntervalMs() const {
            return m_nMinSendIntervalMs;
        }
        int32_t GetThrottleMode() const {
            return m_nThrottleMode;
        }
        // 1: relayed only as a forwarded copy of what its owner sent (on-foot, block 9); 0: from the
        // dirty state.
        int32_t GetRelayMode() const {
            return m_nRelayMode;
        }
        uint16_t GetId() const {
            return m_nId;
        }
        const uint16_t *GetIdAddress() const {
            return &m_nId;
        }

      private:
        void *m_pVftable;               // 0x00 - 0x08
        std::byte m_opaque0008[0x90];   // 0x08 - 0x98
        uintptr_t m_pFieldMetas;        // 0x98 - 0xA0 field descriptors TODO: type
        int32_t m_nFieldCount;          // 0xA0 - 0xA4
        std::byte m_opaque00A4[0x1C];   // 0xA4 - 0xC0
        uint32_t m_nMinSendIntervalMs;  // 0xC0 - 0xC4
        std::byte m_opaque00C4[0x4];    // 0xC4 - 0xC8
        int32_t m_nThrottleMode;        // 0xC8 - 0xCC
        int32_t m_nRelayMode;           // 0xCC - 0xD0
        std::byte m_opaque00D0[0x4];    // 0xD0 - 0xD4
        uint16_t m_nId;                 // 0xD4 - 0xD6

        static void AssertLayout() {
            static_assert(offsetof(C_BlockDescriptor, m_pFieldMetas) == 0x98);
            static_assert(offsetof(C_BlockDescriptor, m_nFieldCount) == 0xA0);
            static_assert(offsetof(C_BlockDescriptor, m_nMinSendIntervalMs) == 0xC0);
            static_assert(offsetof(C_BlockDescriptor, m_nThrottleMode) == 0xC8);
            static_assert(offsetof(C_BlockDescriptor, m_nRelayMode) == 0xCC);
            static_assert(offsetof(C_BlockDescriptor, m_nId) == 0xD4);
        }
    };
    static_assert(sizeof(C_BlockDescriptor) == 0xD8); // the known prefix

    // One forwarded message copy in a record's forward list (0x50 bytes).
    struct S_ForwardEntry {
        std::byte data[0x50]; // 0x00 - 0x50 TODO: fields (replication.md 6.4)
    };
    static_assert(sizeof(S_ForwardEntry) == 0x50);

    // agent+0x7A8: the entity's replication record (state container).
    class C_ReplicationRecord {
      public:
        // The block of type `id`, or null.
        uintptr_t GetBlock(uint32_t id) const {
            return m_pBlocks ? m_pBlocks[id] : 0;
        }
        uintptr_t GetHandlerMap() const {
            return AddressOf(&m_handlerMap);
        }
        uintptr_t GetHandlerEntries() const {
            return m_handlerMap.entries;
        }
        EngineArray<S_ForwardEntry> &GetForwards() {
            return m_forwards;
        }
        void SetHasForwards(uint8_t value) {
            m_bHasForwards = value;
        }
        const Guid &GetGuid() const {
            return m_guid;
        }
        int64_t GetSendTime() const {
            return m_nSendTime;
        }
        int64_t GetSendExtra() const {
            return m_nSendExtra;
        }

      private:
        // Request handlers by message id: {id, handler} entries 0x10 apart, from +8.
        struct S_HandlerMap {
            uintptr_t entries; // 0x00 - 0x08
            std::byte rest[0x8]; // 0x08 - 0x10
        };

        void *m_pVftable;                         // 0x00 - 0x08
        std::byte m_opaque0008[0x78];             // 0x08 - 0x80
        const uintptr_t *m_pBlocks;               // 0x80 - 0x88 blocks by id
        std::byte m_opaque0088[0x18];             // 0x88 - 0xA0
        S_HandlerMap m_handlerMap;                // 0xA0 - 0xB0
        std::byte m_opaque00B0[0xA0];             // 0xB0 - 0x150 (+0x130: last-send tree by block id)
        EngineArray<S_ForwardEntry> m_forwards;   // 0x150 - 0x160
        std::byte m_opaque0160[0x169];            // 0x160 - 0x2C9
        uint8_t m_bHasForwards;                   // 0x2C9 - 0x2CA
        std::byte m_opaque02CA[0x2E];             // 0x2CA - 0x2F8
        Guid m_guid;                              // 0x2F8 - 0x308 ours: "MPRATAVA" + index
        std::byte m_opaque0308[0x18];             // 0x308 - 0x320
        int64_t m_nSendTime;                      // 0x320 - 0x328
        int64_t m_nSendExtra;                     // 0x328 - 0x330

        static void AssertLayout() {
            static_assert(offsetof(C_ReplicationRecord, m_pBlocks) == 0x80);
            static_assert(offsetof(C_ReplicationRecord, m_handlerMap) == 0xA0);
            static_assert(offsetof(C_ReplicationRecord, m_forwards) == 0x150);
            static_assert(offsetof(C_ReplicationRecord, m_bHasForwards) == 0x2C9);
            static_assert(offsetof(C_ReplicationRecord, m_guid) == 0x2F8);
            static_assert(offsetof(C_ReplicationRecord, m_nSendTime) == 0x320);
            static_assert(offsetof(C_ReplicationRecord, m_nSendExtra) == 0x328);
        }
    };
    static_assert(sizeof(C_ReplicationRecord) == 0x330); // the known prefix

    // agent+0xB48: the replication link, marked dirty (+0x40 |= 1) by each state step.
    class C_ReplicationLink {
        void *m_pVftable; // 0x00 - 0x08
    };

    // agent+0xBC8 (client): the block receiver; +0x08 its agent.
    class C_BlockReceiver {
      public:
        uintptr_t GetAgent() const {
            return m_pAgent;
        }

      private:
        void *m_pVftable;  // 0x00 - 0x08
        uintptr_t m_pAgent; // 0x08 - 0x10 the C_Agent it belongs to

        static void AssertLayout() {
            static_assert(offsetof(C_BlockReceiver, m_pAgent) == 0x8);
        }
    };
} // namespace AvatarMP::SDK
