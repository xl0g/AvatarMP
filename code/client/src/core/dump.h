#pragma once

#include <string>

namespace AvatarMP::Core {
    // Writes the game executable as it is mapped (unpacked) to a PE file Ghidra can load.
    bool DumpGameImage(const std::string &path);
} // namespace AvatarMP::Core
