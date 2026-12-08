#pragma once

#include <string>
#include <vector>

struct ID3D12Resource;

namespace AvatarMP::Game {
    // The game's assets served from files of ours (docs/re/asset_streaming.md), as the Snowdrop mod
    // loaders do with loose files in the game folder, but from any path and without touching it:
    //   LoadFile 0x1432E7430(stream, path, flags): one-shot files (textures...). With flag 1 << 10 it skips
    //     the archives and opens `path` with CreateFileA: we give our file's absolute path.
    //   Stream 0x14027A820(a1, path, flag): streamed files (meshes...), read from disk while the global
    //     "no mesh streaming" byte is set.
    // Paths compare case-insensitively, '\' and '/' alike.
    bool InitAssetOverrides();
    void SetAssetOverride(const std::string &gamePath, const std::string &file); // empty file: removed
    std::vector<std::pair<std::string, std::string>> AssetOverrides();
    // Every distinct path the game opens from now on, to AvatarMP/asset_paths.log (finding what to replace).
    void SetAssetLogging(bool on);
    // The next request of a served texture loads it anew, past the texture cache (after its file changed).
    void ReloadAssetOverride(const std::string &gamePath);
    // A game texture recoloured (its luminance times r g b, 0..1) into a file of ours and served, loaded anew on
    // its next request. The game's original is kept as asset_dump/orig_<name> (the first call needs the full path).
    bool TintTexture(const std::string &gamePath, float r, float g, float b, std::string *error);
    // A game texture made one colour (BC1: r g b, the masks' channels; BC7: a normal's x y z, x also into alpha), served and
    // shown now as TintTexture.
    bool FillTexture(const std::string &gamePath, const uint8_t rgba[4], std::string *error);
    // The game's own texture back (shown now, no longer served).
    bool RestoreTexture(const std::string &gamePath, std::string *error);
    // A texture file of ours (an absolute or game-relative path) served for a game texture (its full path) and
    // written into the loaded one now, if it is loaded.
    bool ShowTexture(const std::string &gamePath, const std::string &file, std::string *error);
    // An STF written into the loaded texture of that path, from memory (no file: the game may hold the one it read open).
    bool UploadLoadedTexture(const std::string &gamePath, const std::vector<uint8_t> &stf, std::string *error);
    // The GPU texture of that loaded path (width, block bytes 8 or 16), with a reference of ours; null when not
    // loaded. Main thread (the game's texture cache).
    ID3D12Resource *LoadedTextureResource(const std::string &gamePath, uint32_t width, uint32_t blockBytes);
    // The next `requests` DirectStorage reads traced (caller, file, offset, size, name).
    void SetDirectStorageLog(int requests);
    // The files LoadFile reads whose path contains `match` written to AvatarMP/asset_dump (empty: off).
    void SetAssetDump(const std::string &match);
    // A whole file of the game's (its archives) written to `file`, read as its texture loader does.
    bool SaveGameFile(const std::string &gamePath, const std::string &file, size_t *size);
} // namespace AvatarMP::Game
