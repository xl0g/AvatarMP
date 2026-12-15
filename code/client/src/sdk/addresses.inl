// Every game address the client uses (sdk/patterns.h), game build kGameVersion (shared/constants.h).
// RVAs from 0x140000000. Ported to a new build with tools/re/port.py --registry; the CODE bytes come
// from tools/re/registry_signatures.py. Keep one entry per line (the tools parse them).
// Entries marked "(call site not migrated)" are checked here while their file still holds its own
// constant (files another change is rewriting); move the call site when that change lands.

// --- Teleport (game/teleport.cpp, docs/re/teleport_controller.md) ---
AVATARMP_VTABLE(TeleportController_PlayerVtable, 0x597B820) // the player agent's controller (derived)
AVATARMP_CODE(ReplicationLink_Mark, 0x9D7FD0, "08 51 40 C3 CC CC CC CC CC CC CC CC CC CC CC CC")           // (link, 1): link+0x40 |= 1
AVATARMP_DATA(ServerTimer, 0x99A1590)                       // int64 *: the server thread's timer (ms)

// --- Forms (game/forms.cpp, docs/design/forms.md 3, docs/re/human_capsule.md 1.2) ---
AVATARMP_VTABLE(PhysicsCharacter_Vtable, 0x60DBB48)        // the local player's physics character
AVATARMP_CODE(PhysicsCharacter_SetPosition, 0x3436280, "48 89 6C 24 18 56 48 83 EC 50 8B 81 98 01 00 00") // (pc, feet, keepVertical, syncBody)
AVATARMP_CODE(NavQuery_SetLayer, 0x1F658E0, "8B 02 89 81 38 24 00 00 C3 CC CC CC CC CC CC CC")            // (navq, const int *layer)
AVATARMP_CODE(Agent_ToSpawnRecord, 0xD7A420, "48 8B 81 C0 0A 00 00 48 85 C0 74 09 48 8B 40 28")           // (agent) -> C_SpawnRecord *

// --- Human retarget (game/retarget.cpp, docs/re/play_as_human.md) ---
AVATARMP_CODE(Skeleton_Of, 0x2D5E760, "F6 81 84 00 00 00 40 74 36 48 8B 81 08 01 00 00")                    // (holder, 0) -> skeleton resource
AVATARMP_DATA(SectorScale, 0x60C1C8C)                        // float: a sector unit in metres
AVATARMP_CODE(Pose_BoneIndex, 0x3DF0500, "48 89 5C 24 08 57 48 83 EC 20 48 8B DA 48 8B F9")                 // (pose, name) -> bone index or -1
AVATARMP_CODE(Animation_Evaluate, 0x18CDBB0, "48 8B C4 53 48 81 EC 80 00 00 00") // (instance, frame, ...) per character, job thread
AVATARMP_CODE(Animation_GraphEvaluate, 0x18CDDC0, "48 8B C4 48 89 48 08 55 53 41 56") // (graph, context, pose = instance+0x11F0, ...)
AVATARMP_CODE(Weapon_Attach, 0x413EAE0, "48 8B C4 48 89 58 08 57 48 81 EC D0 00 00 00") // (attach, owner instance, owner entity matrix)
AVATARMP_CODE(Transform_ToRows, 0x180E500, "48 83 EC 68 0F 29 74 24 50 33 C0 0F 29 7C 24 40")               // (transform *, float[16] out)
AVATARMP_CODE(Entity_SetMatrix, 0x2E021C0, "0F 10 02 0F C2 81 60 01 00 00 00 0F 50 C0 83 F8 0F")               // (entity, const float[16])
AVATARMP_CODE(Weapon_OwnerInstance, 0x3F966A0, "40 53 48 83 EC 20 48 8B D9 48 8B 09") // (weapon) -> its owner's animation instance
AVATARMP_CODE(Weapon_Update, 0x401D400, "44 88 4C 24 20 55 56 57 48 8D AC 24 60 FF FF FF")
AVATARMP_CODE(Weapon_UpdateSetMatrixReturn, 0x401DB3F, "F3 41 0F 11 B6 A0 01 00 00 F3 41 0F 11 BE A4 01 00 00")   // inside Weapon_Update: its Entity_SetMatrix call's return
AVATARMP_CODE(Pose_BoneModelTransform, 0x180A660, "48 89 74 24 18 48 89 7C 24 20 55 41 54 41 57 48 8D 6C 24 C1")        // (pose, out, bone, instance, -1)
AVATARMP_CODE(AnimInstance_World, 0x1859AF0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20")             // (instance, out float[16]) world matrix
AVATARMP_CODE(Weapon_RenderComponent, 0x3598EA0, "40 53 48 83 EC 20 48 8B 01 48 8B D9 FF 50 10 3C 03")         // (*(weapon+0xA0)) -> render component
AVATARMP_CODE(NpcController_GroundSnap, 0x3B83D70, "48 8B C4 55 53 56 48 8D A8 88") // client NPC controller vtable slot 45
AVATARMP_CODE(RenderComponent_SetVisible, 0x2D23890, "48 89 74 24 18 57 48 83 EC 20 44 0F B6 81 84 00 00 00") // (rc, visible)
AVATARMP_CODE(Physics_TakeOut, 0x3430770, "? ? ? ? ? A7 1C 4E E9 ? ? ? ? 84 2A 12 FB")                // (body): out of the physics world
AVATARMP_CODE(Agent_SetVisible, 0x3819830, "C7 81 4C 0C 00 00 00 00 80 BF 88 91 EC 0C 00 00")               // (agent, u8 visible), photo mode's toggle
AVATARMP_CODE(RenderNode_Show, 0x2E011C0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57")                // (node, u8 show, u8)
AVATARMP_CODE(Simulation_Update, 0x2C38C40, "48 89 4C 24 08 55 53 56 57 41 57 48 8D AC 24 40 FF FF FF")
