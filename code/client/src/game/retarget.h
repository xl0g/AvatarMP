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
    // A form (game/forms.h) follows our Na'vi: its client replica placed on `source` (our Na'vi's client
    // agent) every frame, the Na'vi hidden, the camera the form's; no bone retarget and the replica's own
    // graph untouched (it plays its own locomotion). serverTarget: the form's server agent. 0s: off.
    void SetFormFollow(uintptr_t replica, uintptr_t source, uintptr_t serverTarget);
    bool FormFollowing();
    // The form's replica that far above the Na'vi (a flying form while the Na'vi is on foot).
    void SetFormFollowLift(float metres);
    // Main thread: a client agent's bone in the world, a row-vector 4x4 (rows 0-2 its axes, row 3 its
    // position, absolute); the agent's root when `bone` is empty or not in its skeleton. Our own Na'vi
    // stands for the human we play (SetRetargetFollow). False when it is not read (World.attachProp).
    bool AgentBoneWorld(uintptr_t agent, const char *bone, float world[16]);
    // A client agent's drawn height (metres, highest bone minus lowest; 0 when its pose is not read).
    float DrawnHeight(uintptr_t agent);
    // Test probe: how far the agent's bones moved in its own body since the last call (mean, metres; -1
    // on the first call for an agent or when its pose is not read). Main thread, one agent at a time.
    float DrawnPoseChange(uintptr_t agent);
    // A named animation variable of a client NPC agent (its NPC variable object): the value's address, 0
    // when it has none. Read it guarded.
    uintptr_t NpcVariableAddress(uintptr_t agent, const char *name);
    // An agent's (server or client) phantom bodies taken out of the physics world, as for the follower.
    void DisableFollowerPhantoms(uintptr_t agent);
    // Game's server thread, every tick.
    void RetargetServerTick();
    // The animation instances to use, when the agents' were not found (test).
    void SetRetargetInstances(uintptr_t targetInstance, uintptr_t sourceInstance);


    // From the animation update hook (game/player_clone.cpp), before and after the game's update of
    // `agent`. Before: whether what we wrote last frame was still there (who else writes the pose).
    void RetargetBeforeUpdate(uintptr_t agent);
    void RetargetAfterUpdate(uintptr_t agent);
} // namespace AvatarMP::Game
