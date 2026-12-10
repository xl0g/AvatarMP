#pragma once

#include <cstdint>
#include <vector>

namespace AvatarMP::Game {
    // Runtime retarget, first test (docs/re/play_as_human.md 11): every frame, right after the
    // `target` agent's animation update, each of its bones that has a namesake in `source`'s skeleton
    // takes the source bone's rotation; its position is the source bone's offset from the source pelvis
    // times `scale`, from the target's own pelvis. Client agents. target 0: off.
    // Hooks the per-character animation evaluation (0x1418CDBB0), where the retarget writes the local
    // rotations of the target's pose.
    bool InitRetarget();
    void SetRetargetTest(uintptr_t target, uintptr_t source, float scale);
    // The client agent's skeleton can be read (its bone name map): a replica just built may not have
    // it for a while, and a retarget set up before it maps no bone (an idle human without hands).
    bool RetargetSkeletonReady(uintptr_t agent);
    // 0 local copy, 1 rest-relative, 2 world space (the default).
    void SetRetargetMode(uint32_t mode);
    // Test: the Na'vi left shown and the human 1.5 m to its right, to compare the two poses.
    void SetRetargetSideBySide(bool on);
    // Test: the human's heading this many degrees off the Na'vi's.
    void SetRetargetYawOffset(float degrees);
    // The human's drawn matrices rebuilt from the retargeted pose after its update (default on).
    void SetRetargetRebuild(bool on);
    // Test switches: "server", "aim", "weaponaway".
    void SetRetargetLift(int bone, float offset);
    void SetRetargetSpread(float metres);
    int RetargetSkeleton(float *positions, int *parents, int max);
    int AttachedObjects(uintptr_t agent, int index, int show, uintptr_t *out, int max);
    void SetRetargetSwitch(const char *name, bool on);
    // The NPC's own weapon variable held at none (default on).
    void SetRetargetNoNpcWeapon(bool on);
    // Test: retarget only these target bones (none: all).
    void SetRetargetOnly(const std::vector<int> &bones);
    // The human follows the Na'vi: its server agent placed on `serverSource` every server tick, its
    // client replica (the retarget's target) on the source every frame. 0: off.
    void SetRetargetFollow(uintptr_t serverTarget, uintptr_t serverSource);
    // A human follows our Na'vi and is drawn with its pose (SetRetargetFollow on).
    bool RetargetFollowing();
    // Game's server thread, every tick.
    void RetargetServerTick();
    // The animation instances to use, when the agents' were not found (test).
    void SetRetargetInstances(uintptr_t targetInstance, uintptr_t sourceInstance);


    // From the animation update hook (game/player_clone.cpp), before and after the game's update of
    // `agent`. Before: whether what we wrote last frame was still there (who else writes the pose).
    void RetargetBeforeUpdate(uintptr_t agent);
    void RetargetAfterUpdate(uintptr_t agent);
} // namespace AvatarMP::Game
