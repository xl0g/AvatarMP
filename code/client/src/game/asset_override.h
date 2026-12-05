#pragma once

#include <string>
#include <vector>

namespace AvatarMP::Game {
    // The game's assets served from files of ours (docs/re/asset_streaming.md), as the Snowdrop mod
    // loaders do with loose files in the game folder, but from any path and without touching it:
    //   LoadFile 0x1432E7410(stream, path, flags): one-shot files (textures...). With flag 1 << 10 it skips
    //     the archives and opens `path` with CreateFileA: we give our file's absolute path.
    //   Stream 0x14027A800(a1, path, flag): streamed files (meshes...), read from disk while the global
    //     "no mesh streaming" byte is set.
    // Paths compare case-insensitively, '\' and '/' alike.
    bool InitAssetOverrides();
    void SetAssetOverride(const std::string &gamePath, const std::string &file); // empty file: removed
    std::vector<std::pair<std::string, std::string>> AssetOverrides();
    // Every distinct path the game opens from now on, to AvatarMP/asset_paths.log (finding what to replace).
    void SetAssetLogging(bool on);
    // The next `requests` DirectStorage reads traced (caller, file, offset, size, name).
    void SetDirectStorageLog(int requests);
    // The files LoadFile reads whose path contains `match` written to AvatarMP/asset_dump (empty: off).
    void SetAssetDump(const std::string &match);
    // A whole file of the game's (its archives) written to `file`, read as its texture loader does.
    bool SaveGameFile(const std::string &gamePath, const std::string &file, size_t *size);
} // namespace AvatarMP::Game
