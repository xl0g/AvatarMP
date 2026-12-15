#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>

// The network layout of a player's movement block (docs/design/sync.md): the value fields of the
// owner's active movement-context block (on foot 9, riding 11, flying 10), in this order, packed
// back to back. Read by the owner's game module (capture), the server (size check), the receivers'
// snapshot policy (which bytes are positions and angles) and the game module again (into the
// character's block). Pure data: no game, no Windows.
//
// Each value V+off has its dirty byte at V+off-8 and its listener node at V+off-0x10
// (docs/re/clone_context_tick.md 2).
namespace AvatarMP::Shared::Sync {
    // The block kinds, as the movement context types that write them (docs/re/riding.md 1). Same
    // values as Game::MovementKind.
    enum class MoveKind : uint8_t {
        None   = 0,
        OnFoot = 2,
        Flying = 7, // ikran
        Riding = 8, // direhorse
    };

    struct BlockField {
        uint16_t offset;
        uint16_t size;
    };

    // On foot (docs/re/guest_requests_mounts.md 1.3, clone_context_tick.md 2). Left out: the moving
    // platform (+0x3A8..: ids differ between games). +0x48 position, +0x68 look yaw/pitch, +0x190
    // heading, +0x30 the reset flag (docs/re/native/replication.md 2.2).
    inline constexpr BlockField kOnFootFields[] = {{0x48, 12}, {0x68, 8}, {0x80, 4}, {0x98, 1}, {0xB0, 1}, {0xC8, 1}, {0xE0, 1}, {0xF8, 4}, {0x110, 4}, {0x128, 4},
        {0x160, 8}, {0x178, 4}, {0x190, 4}, {0x1A8, 4}, {0x220, 4}, {0x238, 1}, {0x250, 1}, {0x268, 1}, {0x280, 1}, {0x390, 1},
        {0x298, 4}, {0x2B0, 4}, {0x2C8, 4}, {0x2E0, 8}, {0x2F8, 4}, {0x310, 4}, {0x328, 4}, {0x30, 1}};
    // Ground riding (guest_requests_mounts.md 1.4, mounts_v2.md 1.1): every value the writer
    // 0x142968BB0 sets, the receiver's and the ones only observers read (+0xE0 mount euler, +0x120,
    // +0x218..). +0x80 rider position, +0xC0 mount position.
    inline constexpr BlockField kRidingFields[] = {{0x48, 4}, {0x60, 12}, {0x80, 12}, {0xA0, 12}, {0xC0, 12}, {0xE0, 12}, {0x100, 12}, {0x120, 16}, {0x140, 4}, {0x158, 4},
        {0x170, 4}, {0x188, 1}, {0x1A0, 4}, {0x1B8, 4}, {0x1D0, 4}, {0x1E8, 4}, {0x200, 4}, {0x218, 4}, {0x230, 4}, {0x248, 4}};
    // Flying (guest_requests_mounts.md 1.5). Left out: +0x168 (0x68 bytes, its layout not read).
    inline constexpr BlockField kFlyingFields[] = {{0x30, 4}, {0x48, 4}, {0x60, 12}, {0x80, 12}, {0xA0, 12}, {0xC0, 12}, {0xE0, 12}, {0x100, 12}, {0x120, 4}, {0x138, 4},
        {0x150, 4}, {0x1E0, 24}, {0x208, 4}, {0x220, 4}, {0x238, 4}, {0x250, 4}, {0x268, 4}, {0x280, 4}, {0x298, 4}, {0x2B0, 4},
        {0x2C8, 4}, {0x2E0, 1}, {0x2F8, 1}, {0x310, 1}, {0x328, 1}, {0x340, 1}};

    template <size_t N>
    constexpr size_t PackedSize(const BlockField (&fields)[N]) {
        size_t total = 0;
        for (const auto &field : fields) {
            total += field.size;
        }
        return total;
    }

    inline constexpr size_t kNoField = SIZE_MAX;

    // Where the network packs the field at `offset` of the block, kNoField if it is not sent.
    template <size_t N>
    constexpr size_t PackedAt(const BlockField (&fields)[N], uint16_t offset) {
        size_t at = 0;
        for (const auto &field : fields) {
            if (field.offset == offset) {
                return at;
            }
            at += field.size;
        }
        return kNoField;
    }

    inline constexpr size_t kMaxPackedMovement = std::max({PackedSize(kOnFootFields), PackedSize(kRidingFields), PackedSize(kFlyingFields)});

    // What the snapshot policy and the drive need to know of a kind: its fields, size, and where the
    // positions and angles are in the packed bytes.
    struct KindLayout {
        MoveKind kind;
        const BlockField *fields;
        size_t fieldCount;
        size_t packed;
        size_t riderAt;   // v3: on-foot or rider position
        size_t mountAt;   // v3: the mount's position (kNoField on foot)
        size_t eulerAt;   // v3 radians: the mount's angles (riding/flying +0xE0), interpolated the short way
        size_t headingAt; // f radians: on-foot heading +0x190
        size_t lookAt;    // f2 radians: on-foot look yaw/pitch +0x68
        size_t resetAt;   // u8: on-foot reset flag +0x30 (kNoField elsewhere)
    };

    inline constexpr KindLayout kKindLayouts[] = {
        {MoveKind::OnFoot, kOnFootFields, std::size(kOnFootFields), PackedSize(kOnFootFields), PackedAt(kOnFootFields, 0x48), kNoField, kNoField, PackedAt(kOnFootFields, 0x190),
            PackedAt(kOnFootFields, 0x68), PackedAt(kOnFootFields, 0x30)},
        {MoveKind::Riding, kRidingFields, std::size(kRidingFields), PackedSize(kRidingFields), PackedAt(kRidingFields, 0x80), PackedAt(kRidingFields, 0xC0), PackedAt(kRidingFields, 0xE0), kNoField,
            kNoField, kNoField},
        {MoveKind::Flying, kFlyingFields, std::size(kFlyingFields), PackedSize(kFlyingFields), PackedAt(kFlyingFields, 0x80), PackedAt(kFlyingFields, 0xC0), PackedAt(kFlyingFields, 0xE0), kNoField,
            kNoField, kNoField},
    };

    constexpr const KindLayout *LayoutOf(MoveKind kind) {
        for (const auto &layout : kKindLayouts) {
            if (layout.kind == kind) {
                return &layout;
            }
        }
        return nullptr;
    }

    constexpr const KindLayout *LayoutOf(uint8_t kind) {
        return LayoutOf(static_cast<MoveKind>(kind));
    }

    // A sample's kind and size agree (what the server and the receivers check first).
    constexpr bool ValidKindSize(uint8_t kind, size_t size) {
        const KindLayout *layout = LayoutOf(kind);
        return layout && layout->packed == size;
    }

    static_assert(PackedAt(kOnFootFields, 0x48) == 0);
    static_assert(PackedSize(kOnFootFields) == 102);
    static_assert(kMaxPackedMovement <= 255);
} // namespace AvatarMP::Shared::Sync
