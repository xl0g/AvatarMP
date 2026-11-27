#pragma once

#include <cstdint>

namespace AvatarMP::Game {
    // Runtime retarget, first test (docs/re/play_as_human.md 11): every frame, right after the
    // `target` agent's animation update, each of its bones that has a namesake in `source`'s skeleton
    // takes the source bone's rotation; its position is the source bone's offset from the source pelvis
    // times `scale`, from the target's own pelvis. Client agents. target 0: off.
    void SetRetargetTest(uintptr_t target, uintptr_t source, float scale);

    // Probe: who writes `agent`'s bone matrices. The page holding them is guarded; each write to it
    // (up to `writes` of them, the guard re-armed after each) traces the instruction's address.
    void ProbePoseWriter(uintptr_t agent, int writes);

    // From the animation update hook (game/player_clone.cpp), before and after the game's update of
    // `agent`. Before: whether what we wrote last frame was still there (who else writes the pose).
    void RetargetBeforeUpdate(uintptr_t agent);
    void RetargetAfterUpdate(uintptr_t agent);
} // namespace AvatarMP::Game
