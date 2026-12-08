#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    // Warpaint masks of ours (docs/re/warpaint.md). A paint item's type names its masks by path
    // (myTextureData: body +0x00, head +0x10, first-person arms +0x20); a mask is BC5, 1024², R and G each
    // the coverage of one paint layer, coloured by the worn paint colour item (slot 24).
    //
    //   our R/G canvas ──BC5 + mips──▶ AvatarMP/paint/<file>.stf ──served as──▶ amp/paint/<name>.dds
    //   the item type's path pointer ──▶ that name ──▶ its wearers take it off and wear it again
    //
    // The type is shared by everyone wearing that item: one item per painted player.
    enum class PaintPart : uint32_t { Body = 0, Head = 1, Arms = 2 };

    // A canvas: side² texels of 2 bytes (R layer, G layer), side a power of two from 4 to 1024. Main
    // thread. Empty canvas: the game's own mask back.
    // live: while painting. The first call puts a new path on the item and re-equips its wearers; the next ones
    // write the same texture on the GPU in place (no re-equip, the paint shows on the frame). A canvas of a
    // size other than 1024 goes through a new path as without live.
    bool SetItemPaint(const uint8_t *guid, PaintPart part, const std::vector<uint8_t> &rg, int side, std::string *error, bool live = false);
    // Every mask of ours taken back (module unload, disconnect). Main thread.
    void RestoreAllPaint();
    // Game's server thread: the wearers of the items whose masks changed wear them again.
    void WarpaintServerTick(uintptr_t localAgent);
} // namespace AvatarMP::Game
