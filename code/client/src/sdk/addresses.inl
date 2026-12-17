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
AVATARMP_CODE(Agent_SetVisible, 0x3819830, "C7 81 4C 0C 00 00 00 00 80 BF 88 91 EC 0C 00 00") // (agent, u8 visible), photo mode toggle; writes agent+0xC4C = -1
AVATARMP_CODE(RenderNode_Show, 0x2E011C0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57")                // (node, u8 show, u8)
AVATARMP_CODE(Simulation_Update, 0x2C38C40, "48 89 4C 24 08 55 53 56 57 41 57 48 8D AC 24 40 FF FF FF")

// --- Server world (game/server_world.cpp, docs/re/spawn.md, locomotion.md, world.md, world_control.md) ---
AVATARMP_DATA(ServerRealm, 0x98ADBC0)                       // realm object *: NPC configs +0x98, props +0x58
AVATARMP_DATA(ClientRealm, 0x98ADBB8)                       // realm object *: the client's prop infos +0x58
AVATARMP_CODE(Settings_String, 0x27B1910, "48 83 EC 28 E8 ? ? ? ? 48 8B C8 48 8B 10 48 83 C4 28")               // (setting) -> engine string
AVATARMP_DATA(NullGuid, 0x9A832E8)                          // the null 128-bit GUID
AVATARMP_VTABLE(MoveTargetHolder_Vtable, 0x58DF998)         // Holder<MoveTarget>
AVATARMP_VTABLE(WorldClock_Vtable, 0x5AA8128)               // the clock at world+0x2A0
AVATARMP_CODE(WorldClock_SetTime, 0x1269780, "81 FA 00 5C 26 05 0F 87 ? ? ? ? 48 89 5C 24 10")            // (clock, real ms of the day, freeze, &mode)
AVATARMP_CODE(Weather_SetTarget, 0xD737F0, "40 53 56 57 48 83 EC 30 48 8B D9 49 8B F1 48 8B 49 40")              // (state machine, &id, ms, &changeType, bool, bool)
AVATARMP_DATA(AiSpawningGate, 0x8DCE1D9)                    // u8: the game's AI spawning on
AVATARMP_CODE(Ambient_Disable, 0xAD4680, "48 8B C4 41 56 48 83 EC 60 48 89 58 08 48 89 68 18")                // (ambient, 0, 0)
AVATARMP_CODE(Ambient_Enable, 0xAD67E0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20")                 // (ambient)
AVATARMP_CODE(Quest_Skip, 0xF46560, "48 89 5C 24 18 57 48 83 EC 20 49 8B D8 E8")         // (qs, uid, &reason)
AVATARMP_CODE(Quest_InstanceByUid, 0xEB9EB0, "48 89 5C 24 08 48 89 7C 24 10 44 8B 49 38") // (qs, uid) -> instance
AVATARMP_PATTERN(WorldOwner_Tick, "48 89 5C 24 18 57 48 83 EC 20 48 8B F9 48 8D 4C", 0)
AVATARMP_PATTERN(SpawnManager_SpawnNpc, "48 8B C4 55 53 48 8D A8 68 FF FF FF 48 81 EC 88 01 00 00 48 89 70", 0) // returns the C_SpawnRecord or null
AVATARMP_PATTERN(SpawnManager_DespawnGroup, "48 89 74 24 10 57 48 83 EC 20 48 8B F1 48 8B 49 28 E8", 0)          // (manager, const Guid *group)
AVATARMP_PATTERN(SpawnManager_Ctor, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B EA 48 8B D9 E8 ? ? ? ? 33", 0) // (self, world)
AVATARMP_CODE(PlayerMount_Spawn, 0xAD5290, "48 8B C4 48 89 58 08")       // SpawnPlayerMount
AVATARMP_CODE(SpawnAgentForRecord, 0xF1E980, "48 8B C4 48 89 58 18")
AVATARMP_CODE(Ghost_Activate, 0x1437890, "40 55 53 56 41 55 41 56")      // the level's decor people
AVATARMP_PATTERN(OperatorNew, "33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 33", 0x7C270) // (size) -> game heap
AVATARMP_PATTERN(MoveRequest_Ctor, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 33 ED 48 8B F1 89", 0x8A84B0)
AVATARMP_PATTERN(MoveRequest_Dtor, "48 89 5C 24 08 57 48 83 EC 20 48 8B D9 48 8B 89 08", 0x8C14B0)
AVATARMP_CODE(MoveTarget_Ctor, 0x1AC2820, "45 33 C9 48 8D 05 ? ? ? ? 48 89 01 48 8D 05 ? ? ? ?")               // its pattern also matches 0x141ABDAB0: by address
AVATARMP_PATTERN(MoveComponent_Request, "48 89 5C 24 18 56 57 41 56 48 83 EC 20 48 8B F1 49", 0x132E9D0)
AVATARMP_PATTERN(Entity_SetPosition, "40 53 48 83 EC 40 8B 02 48 8B", 0x2E02550)
AVATARMP_PATTERN(Entity_SetHeading, "48 83 EC 38 F3 0F 10 81", 0x9D7A60)
AVATARMP_PATTERN(Animation_SyncMatrix, "48 89 5C 24 08 57 48 83 EC 40 0F 10 02 48 8B F9", 0x295D5F0) // (animation side, matrix)
AVATARMP_PATTERN(ActionController_PushMoveTo, "40 56 41 56 48 83 EC 28 48 89", 0x9C3730)
AVATARMP_PATTERN(RefCounted_Release, "40 53 48 83 EC 20 8B 41 08 48 8D", 0x32611B0)
AVATARMP_PATTERN(Perception_Off, "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 41 56 41 57 48 83 EC 20 48 8B F1 E8", 0xC24AB0)
AVATARMP_CODE(Prop_Spawn, 0x1555100, "40 57 41 56 48 81 EC 88 02 00 00 4C 8B 42 70 48 8B FA")                    // (prop system, request) -> entity
AVATARMP_CODE(Prop_Despawn, 0x14C43E0, "40 55 56 57 41 56 48 8D AC 24 38 FC FF FF 48 81 EC C8 04 00 00")                  // (prop system, request)
AVATARMP_DATA(InvalidEntity, 0x8DFB388)                     // u32: "make a new entity id"
AVATARMP_CODE(Record_SetOrder, 0x126A330, "40 53 56 57 41 56 48 83 EC 28 49 8B 00 4D 8B F1")               // (record, &status, &order, &reason, bool, bool)
AVATARMP_VTABLE(AnimStateOrder_Vtable, 0x5ABABD8)           // SetAnimationState order
AVATARMP_VTABLE(SpawnRecord_Vtable, 0x5A91C38)
AVATARMP_VTABLE(DoNothingOrder_Vtable, 0x59E1D40)
AVATARMP_CODE(MoveComponent_Stop, 0x133AF70, "48 89 74 24 20 57 B8 70 25 00 00 E8 ? ? ? ?")            // (movement component, const int *request id)
AVATARMP_CODE(Agent_SetFaction, 0xD70710, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9")               // server agent vtable +0x250: (agent, faction *)
AVATARMP_CODE(Agent_HiddenCheck, 0x4264050, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D 79 28")
AVATARMP_CODE(Hud_AnyHasFlags, 0x2C1B060, "8B 41 18 83 E8 01")
AVATARMP_CODE(Hud_TopHasFlags, 0x2C746E0, "83 79 18 00")

// --- Mounts (game/mounts.cpp, docs/re/mounts.md, mounts_v2.md) ---
AVATARMP_VTABLE(NpcVariables_Vtable, 0x633CB88)              // NPC animation variables (0x2B90 bytes)
AVATARMP_PATTERN(Mount_SpawnForAgent, "48 83 EC 48 41 8B 01 4C 8D 4C", 0xC0B400)  // thunk: (mc, position, heading, &type, 0)
AVATARMP_PATTERN(Mount_Up, "40 53 55 56 57 41 56 41 57 48 83 EC 58 41", 0xB7C290) // (rider, mount, &kind)
AVATARMP_PATTERN(Mount_Dismount, "48 89 5C 24 18 48 89 74 24 20 41 56 48 83 EC 30 48 8B", 0xAD50D0) // (mc)
AVATARMP_PATTERN(Record_CancelOrder, "85 D2 74 28 4C 8B 41 20 4D 85", 0x11CE3E0)  // (record, order id)
AVATARMP_PATTERN(Entity_SetRotation, "E9 ? ? ? ? 3A 44 A8 57 CA", 0x2E023F0)
AVATARMP_PATTERN(Mount_TriggerBansheeCall, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 50 48 8B EA 49", 0xC11850) // (mc, position, CallTarget *)
AVATARMP_PATTERN(Mount_SetState, "48 89 5C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 20 48 8B 02 48 8B", 0xC06DE0) // (mc, partner GUID, &type, &kind)
AVATARMP_PATTERN(Mount_SetType, "40 55 48 83 EC 30 8B 02 48 8B", 0x295DCA0)       // (mc, &type)
AVATARMP_PATTERN(RemotePose_Update, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B D9 48 8B 49 08 E8 ? ? ? ? 45 33", 0x3CB5170)
AVATARMP_CODE(Ikran_HasPermission, 0x2A74E10, "48 83 EC 38 48 8B 41 08 0F 57 C0")
AVATARMP_CODE(Ikran_HasAbility, 0x2A74E80, "40 55 48 8B EC 48 83 EC 30 48 8B 41 08")
AVATARMP_CODE(Mount_CallRequest, 0xB3D360, "48 89 54 24 10 48 89 4C 24 08 55 56 57 41 55 48") // (mc, request)
AVATARMP_CODE(Mount_CanCallBanshee, 0xC0E770, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 20 48") // (mc, int *error)
AVATARMP_CODE(Mount_CallBlockedHere, 0x244BB70, "48 8B C4 48 89 68 18 57 48 83 EC 70")
AVATARMP_CODE(Mount_PlacementCall, 0xA9D3AF, "E8 ? ? ? ?")    // the placement's call to Mount_CallBlockedHere
AVATARMP_CODE(Mount_CallFailure, 0xBF97D0, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 30")

// --- The human (game/human_camera.cpp, human_capsule.cpp, human_look.cpp; docs/re/human_*.md) ---
AVATARMP_VTABLE(ThirdPersonCamera_Vtable, 0x63EB548)        // +0x170 distance, +0x174 anchor, +0x180 safe point
AVATARMP_PATTERN(ThirdPersonCamera_Update, "48 8B C4 48 89 58 10 48 89 78 20 55 48 8D 68 88", 0x401C510) // (camera, entity)
AVATARMP_CODE(ShapeSet_AddCapsule, 0x33E98D0, "48 89 5C 24 08 55 48 8B EC 48 83 EC 60 8B 81 0C 01 00 00")           // (set, 0, height, radius, x); returns nothing usable
AVATARMP_CODE(ShapeSet_Apply, 0x341E050, "? ? ? ? ? CC 0F 89 ? ? ? ? 0F 8C ? ? ? ?")                // (set): the current entry's shape onto the proxy, feet kept
AVATARMP_CODE(ClientAgent_BuildVisual, 0x37A6D40, "40 55 57 48 8D AC 24 98 FD FF FF 48 81 EC 68 03") // rig + dresser + graph list
AVATARMP_CODE(EngineString_Assign, 0x3299580, "40 53 48 83 EC 20 80 79 0F 00 48 8B D9 74 05 48 8B 01")           // (engine string *, const char *)
AVATARMP_CODE(EngineString_Free, 0x3296FD0, "40 53 48 83 EC 20 80 79 0F 00 48 8B D9 74 15 48 8B 09")             // (engine string *)
AVATARMP_CODE(EngineHeap_Alloc, 0x7CB70, "B2 01 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC")                // (size): the engine's heap, as its arrays grow
AVATARMP_CODE(EngineHeap_Free, 0x7CB90, "B2 01 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC")                 // (pointer)

// --- PvP (game/pvp.cpp, docs/re/respawn.md, friendly_reticle.md, pvp_projectiles.md) ---
AVATARMP_PATTERN(Agent_SetDowned, "40 53 48 83 EC 30 48 8B D9 0F 29 74 24 20 48 8B 49 08 48 8D", 0x9D76E0)
AVATARMP_PATTERN(Agent_SetHealth, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 4C 8B 51", 0x9D7AA0)
AVATARMP_PATTERN(Agent_Kill, "40 53 48 83 EC 20 48 8B D9 45 33 C0 48 8B 89", 0xD13CD0)
AVATARMP_PATTERN(Agent_SkipDowned, "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 48 8B EC 48 83 EC 60 83", 0x1F6E430)
AVATARMP_PATTERN(Relations_IsFriendly, "48 89 5C 24 08 57 48 83 EC 20 48 8B FA 48 8B D9 E8 ? ? ? ? 84 C0 75 35 48 8B 8B 90 06 00 00", 0xD130C0)
AVATARMP_PATTERN(Gun_HitDamage, "4C 89 4C 24 20 4C 89 44 24 18 48 89 4C 24 08 55 56 57 41 54 41 55 48 8D AC 24 50 C0 FF FF", 0x9A5E80)
AVATARMP_CODE(Gun_DamageAmount, 0x909720, "48 83 EC 48")      // sub rsp,48h
AVATARMP_CODE(Gun_DamageAmountB, 0x909670, "40 53 48 83")     // push rbx; sub rsp,30h
AVATARMP_PATTERN(Arrow_HitFilter, "48 8B C4 4C 89 40 18 48 89 48 08 55 57 48 8D A8 C8 FC FF FF", 0x28BE4A0) // CheckArrowHit's cast filter
AVATARMP_PATTERN(ClientRelations_IsFriendly, "48 83 EC 28 48 3B CA 75 07 B0", 0x1DABA30)
AVATARMP_PATTERN(ClientRelations_IsHostile, "48 83 EC 28 48 3B CA 75 07 32 C0 48 83 C4 28 C3 48 8B 89 88 04 00 00 48 8B 92 88 04 00 00 48 85 C9 74 42", 0x1DABAB0)
AVATARMP_PATTERN(Shot_ImpactEffects, "48 8B C4 48 89 50 10 48 89 48 08 55 53 56 57 41 54 41 55 41 56 41 57 48 8D A8 28", 0x4006840)
AVATARMP_CODE(Reticle_AgentHostileNode, 0x3570860, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B CA 48 8B FA 40 32 F6")
AVATARMP_CODE(Reticle_PlayerHostileNode, 0x3572990, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B CA 48 8B FA 40 32 F6")
AVATARMP_PATTERN(Reticle_FactionNode, "48 89 74 24 18 41 56 48 83 EC 20 4C 8B 72 20 48 8B F2 4D 85 F6", 0x1C74DE0)
AVATARMP_CODE(Pin_GetHandle, 0x8A1DD0, "48 83 EC 48 48 63 C2 4C 8D 04 C1 48 8B 44 C1 20")

// --- Session saves (game/session_guard.cpp, core module; docs/re/save_sync.md) ---
AVATARMP_PATTERN(Save_InProgress, "48 83 EC 28 83 B9 9C 00 00 00", 0x16B5670)     // the save indicator's busy check
AVATARMP_PATTERN(Persistence_Tick, "40 56 48 83 EC 30 48 63 01 48 8B F1", 0x9E7A70)
AVATARMP_PATTERN(SaveStore_Enqueue, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 48 8B FA 48 8B D9 48 8B D1 49 8B F0 48 8D 4C 24 50 E8 ? ? ? ? 48 8B CF E8 ? ? ? ? 48 8B 07 0F 57 C0 C6 44 24 38 00 C7 44 24 20 01 00 00 00", 0x16B5BF0)
AVATARMP_PATTERN(SaveStore_MakeResult, "48 89 5C 24 08 57 48 83 EC 20 33 FF 48 8B D9 48 89 39 8D 4F 20 E8", 0x16B58A0)
AVATARMP_PATTERN(Save_FromBuffer, "48 89 5C 24 10 57 48 83 EC 20 48 8B FA 48 8B D9 48 8D 91 50 01 00 00 41 B8 FF FF FF FF 48 8B CF E8", 0x18D7B40)
AVATARMP_CODE(Save_DeserializeTask, 0x999040, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B F1 48 8B DA") // (pc, &result)
AVATARMP_CODE(SaveField_Resolve, 0x1075CE0, "48 89 5C 24 08 57 48 83 EC 20 48 8B 41 08 48 8B D9 0F B7 FA") // (base, field index)

// --- Inventory (game/inventory_watch.cpp, docs/re/inventory.md) ---
AVATARMP_PATTERN(Inventory_AddItem, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8B F1 49 8B F8 48 8B CA", 0)
AVATARMP_PATTERN(Inventory_RemoveItem, "48 89 5C 24 08 48 89 74 24 18 57 48 83 EC 40 49 8B F0 48 8B DA 4C 8B C2 48 8B F9 48 8D 54 24 68 E8 ? ? ? ? 4C 8B 43 08 48 8D 54 24 58 45 33 C9 C6 44 24 20 00 48 8B", 0)
AVATARMP_PATTERN(Inventory_RemoveOne, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 40 49 8B F0 48 8B FA 4C", 0xAAB860)

// --- Checked here, call site not migrated yet: game/guest_movement.cpp (docs/re/replication.md) ---
AVATARMP_CODE(Replication_GetBlock, 0x94D500, "40 55 56 57 41 57 48 83 EC 28 48 8B 05 ? ? ? ?")           // kGetBlockRva
AVATARMP_CODE(Replication_MarkDirty, 0x90A9D0, "48 8B 01 C6 41 08 01 48 85 C0 74 13 0F 1F 40 00")          // kMarkDirtyRva
AVATARMP_CODE(Replication_NewOnFootBlock, 0xF06E550, "40 53 48 83 EC 20 48 83 3D ? ? ? ? 00 48 89 74 24 30")    // kNewOnFootBlockRva: (bool) -> a block 9 instance, 0x3F0 bytes
AVATARMP_CODE(Replication_GrowForward, 0x2A90F70, "48 89 5C 24 10 56 48 83 EC 20 8B F2 48 8B D9 8B 51 0C")       // kGrowForwardRva: (list, capacity)
AVATARMP_CODE(Replication_CollectState, 0x2A91FF0, "40 53 41 56 48 83 EC 38 48 8B 59 08 4C 8B F2 48 85 DB")      // kCollectStateRva: (replication, record)
AVATARMP_DATA(Block_OnFootDescriptor, 0x99A12B0)             // block type descriptors (u16 id at +0xD4)
AVATARMP_DATA(Block_RidingDescriptor, 0x99A13C8)
AVATARMP_DATA(Block_FlyingDescriptor, 0x99A13A0)
AVATARMP_DATA(Block_Tag14Descriptor, 0x99A12B8)
AVATARMP_DATA(Block_Tag82Descriptor, 0x99A1768)
AVATARMP_CODE(Block_OnFootReceive, 0x1082D20, "40 55 56 41 55 41 56 48 8D 6C 24 F8 48 81 EC 08 01 00 00")           // the server's receivers (recv, hdr, block)
AVATARMP_CODE(Block_RidingReceive, 0x1084A00, "48 8B C4 48 89 58 18 48 89 68 20 56 57 41 55 41 56")
AVATARMP_CODE(Block_FlyingReceive, 0x10825D0, "4C 8B DC 49 89 5B 18 49 89 6B 20 56 57 41 54 41 56")

// --- Checked here, call site not migrated yet: features/player/player_native.cpp ---
AVATARMP_PATTERN(Client_Drain, "41 55 41 57 B8 D8 45 00", 0x9D2270)
AVATARMP_PATTERN(Client_EnterClosing, "48 89 5C 24 10 48 89 6C 24 18 48 89 74 24 20 57 48 83 EC 40 48 8B 81", 0x92AE40)
AVATARMP_PATTERN(Server_RemoveConnection, "48 83 EC 28 48 89 54 24 30 48 8D", 0xF314F0)
AVATARMP_PATTERN(Client_Dtor, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 54 41 55 41 56 41 57 48 83 EC 20 4C 8D B9 08", 0x8C2970)
AVATARMP_PATTERN(OperatorDelete, "33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC 48 89 5C 24 20", 0x7C2A0)
AVATARMP_CODE(GuidMap_Find, 0x949550, "48 89 5C 24 18 57 44 8B 49 08 45 85 C9 0F 84 ? ? ? ?")                   // no unique pattern: called from 0x1409EF17D
AVATARMP_CODE(Agent_HealthNative, 0x1D2FF10, "48 8B 81 F0 06 00 00 0F 57 C9 66 0F 6E 40 78 0F 5B C0")

// --- Native mounts (game/native_mount.cpp, docs/re/riding.md; also Mount_Up, Agent_ToSpawnRecord, Block_*Receive) ---
AVATARMP_CODE(Mount_UpRequest, 0xB3F000, "40 57 48 83 EC 20 48 8B F9 48 8B 49 08")       // (mc)
AVATARMP_CODE(Mount_DismountRequest, 0xB3E550, "40 53 48 83 EC 20 48 8B D9 48 8B 49 08") // (mc)
AVATARMP_CODE(Mount_AssignOwned, 0xA8F830, "40 53 55 41 56 48 83 EC 40 4C 8B F2")        // (mc, record)
AVATARMP_CODE(Mount_ReleaseSlot, 0xBD5DA0, "40 56 57 41 56 48 83 EC 30 48 8B F9 4C 8B F2") // (mc, &slot)
AVATARMP_CODE(Mount_IsMounted, 0x28F7CF0, "48 8B 41 18 48 39 05")                         // (mc)

// --- Emotes (game/emotes.cpp, docs/re/emotes.md) ---
AVATARMP_VTABLE(LocalEmotes_Vtable, 0x65333B8)   // agent+0xE68 of the local player
AVATARMP_VTABLE(RemoteEmotes_Vtable, 0x6300260)  // agent+0xE68 of a remote player's replica
AVATARMP_CODE(Emote_PlayLocal, 0x4444480, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 02")    // (component, const Guid *, bool loop): the wheel's play (queue, loop, camera, cancel)
AVATARMP_CODE(Emote_StopLocal, 0x445F4C0, "83 79 18 00 75 0A 48 83 B9 88 00 00 00 00 74 12")    // (component, bool onlyEndLoop)
AVATARMP_CODE(Emote_Play, 0x3E7F2F0, "48 89 5C 24 08 56 57 41 56 48 83 EC 50 48 83 3A 00")         // (component, const Guid *) -> bool: EmoteBase::Play
AVATARMP_CODE(Emote_Stop, 0x3E7FF30, "48 89 5C 24 10 48 89 74 24 18 57 48 83 EC 40 65 48 8B 04 25 58 00 00 00")         // (component, bool force): EmoteBase::Stop

// --- Map references (docs/re/map_markers.md) ---
AVATARMP_VTABLE(MapRef_PlayerVtable, 0x6266888)          // type 3 "Player" (AttachedMapReference)
AVATARMP_VTABLE(MapRef_PlayerWaypointVtable, 0x610A298)  // type 10 "Player Waypoint"
AVATARMP_VTABLE(MapRef_CustomMarkerVtable, 0x6266FC0)    // type 17 "Custom Marker"

// --- Visual swap (docs/re/visual_swap.md) ---
AVATARMP_VTABLE(VisualJob_Vtable, 0x6195470)  // agent+0xA80

// --- Human outfit catalog (game/clothes_catalog.cpp, docs/re/human_clothes_catalog.md 1.2) ---
AVATARMP_CODE(LookTree_Init, 0x1AC1B80, "? ? ? ? ? 2A 0F E9 ? ? ? ? 41 CA 00 A2")     // (tree): VMP thunk
AVATARMP_CODE(LookTree_Load, 0x1E27020, "48 89 4C 24 08 55 53 56 57 48 8D AC 24 98 FD FF FF")     // (tree, const char *path): reads every graph it reaches
AVATARMP_CODE(LookTree_Destroy, 0x1AD83B0, "? ? ? ? ? 7C 0F")  // (tree): VMP thunk

// --- Map blips (game/map_blips.cpp, docs/re/map_markers.md 4, 8) ---
AVATARMP_CODE(MapRefManager_Register, 0x39E2CC0, "48 89 5C 24 10 48 89 6C 24 18 56 48 83 EC 20 49 8B F0")    // (manager, C_ObjectHandle **out, ref)
AVATARMP_CODE(MapRefManager_Remove, 0x3B53D80, "? ? ? ? ? EF 32 C7 E9 ? ? ? ? 52 FC C2 E9 0D")      // (manager, C_ObjectHandle **): queues the removal; the manager deletes the ref
AVATARMP_CODE(MapRef_SetPosition, 0x1F67E50, "F3 0F 10 51 60 4C 8B CA F3 0F 10 41 64 48 8B D1")        // (ref, const float pos[3], bool notify)
AVATARMP_CODE(AttachedMapRef_CtorFromIds, 0x3995210, "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56") // (ref 0xB8, const u8 block[0x108]): "Player", ids from block+0 / +0xF8
AVATARMP_CODE(CustomMarkerMapRef_Ctor, 0x3994730, "48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 41 56")   // (ref 0x98, const float pos[3], icon, color, bool persist)
AVATARMP_CODE(Game_New, 0x7C270, "33 D2 E9 ? ? ? ? CC CC CC CC CC CC CC CC CC")                    // (size): the game's operator new
AVATARMP_CODE(Handle_Release, 0x32611B0, "40 53 48 83 EC 20 8B 41 08 48 8D 51 08 48 8B D9")            // (C_ObjectHandle *)
