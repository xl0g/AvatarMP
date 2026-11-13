#pragma once

namespace AvatarMP::Shared {
    constexpr const char *kGameName = "Avatar: Frontiers of Pandora";
    constexpr const char *kModSlug  = "avatarmp";
    // The game build the client and server agree on: afop.exe's PE timestamp (build of 2026-03-19).
    // TODO: read it from the running executable instead, so a game update shows as a mismatch.
    constexpr const char *kGameVersion = "69bc83b2";
} // namespace AvatarMP::Shared
