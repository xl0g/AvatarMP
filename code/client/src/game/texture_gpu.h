#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct ID3D12Resource;

namespace AvatarMP::Game {
    // The D3D12 texture of an engine texture object (found by its width and block size, 8 or 16 bytes, 0 any; the
    // object's fields or one level down), with a reference of ours; null when none.
    ID3D12Resource *FindTextureResource(uintptr_t object, uint32_t width, uint32_t blockBytes = 0);
    // An STF file's mips (docs/re/asset_streaming.md 2b) written into that texture, in place: what shows changes now.
    bool UploadStf(ID3D12Resource *texture, const std::vector<uint8_t> &data, std::string *error);
} // namespace AvatarMP::Game
