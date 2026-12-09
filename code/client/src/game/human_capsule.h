#pragma once

#include <string>
#include <vector>

namespace AvatarMP::Game {
    // The local player's collision capsule at human size (docs/re/human_capsule.md): two human entries are added
    // to its physics character's shape set and swapped with the stand and crouch entries, then applied (feet
    // kept); off swaps them back. Main thread only.
    std::vector<std::string> HumanCapsuleInfo();
    bool SetHumanCapsule(bool on, float heightRatio, float radiusRatio, std::string &error);
    bool HumanCapsuleOn();
} // namespace AvatarMP::Game
