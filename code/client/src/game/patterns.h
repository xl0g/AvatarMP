#pragma once

#include <cstdint>
#include <string_view>

namespace AvatarMP::Game {
    // First match of an IDA-style pattern ("48 8B 05 ? ? ? ?") in the game's code section, or 0.
    // Only the code section is scanned: the protection's sections hold pages that cannot be read.
    uintptr_t FindPattern(std::string_view pattern);

    // The target of a RIP-relative operand: `disp32` at `operand`, relative to the end of the
    // instruction, `instructionEnd` bytes past the operand.
    uintptr_t ResolveRelative(uintptr_t operand, int instructionEnd);
} // namespace AvatarMP::Game
