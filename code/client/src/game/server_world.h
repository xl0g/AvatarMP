#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace AvatarMP::Game {
    // The game runs its own Rogue server in the process, on a thread of its own: NPCs exist there
    // (docs/re/spawn.md). Installs a hook on that thread's tick (WorldOwner::Tick).
    bool InitServerWorld();
    // Called on the game's server thread after each of its ticks (WorldOwner::Tick, after ours).
    using ServerTickListener = void (*)(uintptr_t worldOwner);
    void SetServerTickListener(ServerTickListener listener);

    struct RemotePlayerPose {
        uint64_t playerId = 0;
        float position[3] {};
        float heading = 0.0f;
        // The shown pose's own motion: horizontal velocity (x, z) and turn rate (rad/s).
        float velocity[2] {};
        float yawRate = 0.0f;
        // What the player is doing besides moving (PlayerEntity's movement state).
        uint8_t crouched  = 0;
        uint8_t airType   = 0;
        uint8_t traversal = 0;
        uint8_t charged   = 0;
        uint16_t jumps    = 0;
    };

    // The other players as the client last heard of them. Each gets a character on the game's
    // server, moved to its pose every server tick, and removed once it is no longer listed.
    void SetRemotePlayers(std::vector<RemotePlayerPose> poses);
    std::vector<RemotePlayerPose> GetRemotePlayers();

    // How well a remote player's character keeps to its pose, over the last second: the gap
    // between them (metres) and the jumps since it was spawned.
    struct PuppetStats {
        float errorMean = 0.0f;
        float errorMax  = 0.0f;
        uint32_t jumps  = 0;
    };
    bool GetPuppetStats(uint64_t playerId, PuppetStats &stats);

    // Game's server thread: an NPC of a config spawned now (its agent, and its spawn record for
    // DespawnNpc), or 0.
    // The core links this one (delay-loaded by its exact signature): keep it for a hot-reloaded module.
    uintptr_t SpawnNpcAt(const char *config, const float position[3], float heading, uintptr_t *record);
    // factionOf: spawned with that config's faction instead of its own.
    uintptr_t SpawnNpcAt(const char *config, const float position[3], float heading, uintptr_t *record, const char *factionOf);
    void DespawnNpc(uintptr_t record);
    // The spawn group of an NPC's record (record+0x50), read while the record is alive, and that
    // group despawned later by its id (the manager looks it up: safe once the record is gone).
    bool ReadNpcGroup(uintptr_t record, uint64_t group[2]);
    void DespawnNpcGroup(const uint64_t group[2]);

    // Places an entity (a client replica as well as a server agent) at a position and heading.
    bool PlaceEntity(uintptr_t entity, const float position[3], float heading);
    // As PlaceEntity, and the agent's movement component pose too (its path follower and navigation keep
    // putting the agent back on it).
    bool PlaceAgent(uintptr_t agent, const float position[3], float heading);

    // Remote characters placed exactly at the player's pose every tick (no walk animation), or
    // walked there with move orders (the default).
    void SetExactPlacement(bool exact);

    // The NPC config remote players' characters (and the F10 test) are spawned from.
    void SetNpcConfig(const std::string &name);

    // Test: on the next server tick, spawns a navi_fake_player at a position, or despawns it.
    void RequestTestSpawn(const float position[3], float heading);
    void RequestTestDespawn();

    // Client agent shown or hidden (photo mode's "Toggle Agent Visibility", 0x143819830; docs/re/
    // play_as_human.md). Re-applied every frame by whoever hides.
    bool SetAgentVisible(uintptr_t clientAgent, bool visible);
    // A remote character's replica hidden where it stands (several at once, unlike the above), or
    // shown again. False when the game's visibility check could not be hooked.
    bool SetReplicaHidden(uintptr_t clientAgent, bool hidden);

    // The server's world rules (Shared::RPC::GameRules): time of day for everyone (negative: the
    // game's own), held there or not, and the game's ambient NPCs. Applied on the game's server.
    void SetWorldRules(float hour, bool frozen, bool ambient);
    // Quests (docs/re/freeroam_start.md 3), on the next server tick: all listed in AvatarMP/quests.txt;
    // the running ones skipped the game's own way (session only).
    void RequestQuestDump();
    void RequestQuestSkip();
    // The server's world_population rule: true, the world holds the server's NPCs only (the game's
    // own spawning refused, docs/design/world_sync.md). Remembered for the next start.
    // The shared clock (Shared::RPC::WorldTime): any thread, the time the server says to follow
    // (applied on the game's server thread when ours is more than 3 game minutes off); and our own
    // time of day as last read (negative: not yet), which the keeper reports.
    void FollowSharedTime(float hour, bool frozen);
    // The world's weather from the server (Shared::RPC::WorldWeather): state 1..5 put in every weather
    // area and locked, 0 left to the game (areas unlocked). Applied on the server thread.
    void FollowSharedWeather(int state, bool immediate);
    float LastWorldHour();
    // The kinds of the game's own population let in (Shared::RPC::Population bits; 0: the server's NPCs only).
    void SetWorldPopulation(uint8_t kinds);
    // The game's HUD hidden (client).
    void SetHudHidden(bool hidden);

    // The NPC config name of an agent (a client or server entity), or false.
    bool ReadAgentConfigName(uintptr_t agent, char *name, size_t size);
    // The NPC config the game makes a mount of that type from (0 ikran, 1 direhorse: cfg+0x7A8), found
    // in the config database once it is read; empty before.
    std::string MountConfigOf(int type);
    // Props (docs/re/world_control.md 2): the game's spawnable ones by name, sorted; one spawned on
    // the game's server where the player is (server thread; its uid out, a line for the trace back),
    // and despawned by its uid.
    std::vector<std::string> PropNames();
    // The prop database's entry for a name (its path at +0x28), 0 when none (docs/re/custom_props.md).
    uintptr_t PropInfoOf(const std::string &name);
    // The prop database: its size and how its entries' +0x00 keys are ordered (docs/re/custom_props.md).
    std::string DescribePropDatabase();
    // The props whose +0x00 key is this one.
    std::string PropByKey(uint32_t key);
    // A prop of our own: a copy of a game prop's spawn info named `name`, loading `graphObject` (a game path, served
    // from our files): s prop and the world's props spawn it by that name.
    std::string RegisterCustomProp(const std::string &name, const std::string &graphObject, const std::string &templateName, int fields = 31);
    std::string SpawnProp(const std::string &name, const float position[3], float heading, uint64_t uid[2], float scale = 1.0f);
    // The same with the prop's full matrix: `rows` its right, up and forward rows (rotation times
    // scale), row vectors as the game lays them.
    std::string SpawnPropRows(const std::string &name, const float position[3], const float rows[9], uint64_t uid[2]);
    bool DespawnProp(const uint64_t uid[2]);
    // Game's server thread: the NPC of a spawn record plays an animation state of its graph in a loop
    // (given again whenever it ends; empty: back to its own behaviour), docs/re/npc_activities.md.
    bool SetNpcActivity(uintptr_t record, const std::string &state);
    // Game's server thread: the agent walks there by itself, as the game's own NPCs do (a locked
    // MoveTo order on the nav-mesh, speed in m/s); nothing placed, no animation written.
    std::string WalkNpcTo(uintptr_t agent, const float position[3], float speed);
    // Server NPCs simulated by one client (WorldNpcEntity, docs/design/world_sync.md), game's server
    // thread. The owner reads its NPC's pose; every other client drives its copy there with native move
    // orders (the human follow's technique): it runs and walks as the game's NPCs do, turns to the
    // owner's heading once stopped, and is teleported when it falls far behind.
    struct NpcPose {
        float position[3] {};
        float heading = 0.0f;
        float velocity[2] {}; // horizontal (x, z), m/s
    };
    bool ReadNpcPose(uintptr_t record, NpcPose &pose);
    // An entity's position (server agent or client replica), read guarded.
    bool ReadEntityPosition(uintptr_t entity, float position[3]);
    // The agent of a spawn record now (0: not made yet, or gone).
    uintptr_t NpcAgent(uintptr_t record);
    // `key` names the copy's driver (its orders and speed estimate) until ForgetNpcDriver.
    void DriveNpcTo(uint64_t key, uintptr_t record, const NpcPose &pose);
    void ForgetNpcDriver(uint64_t key);
    // A player's ground form (docs/design/forms.md 10): its server agent placed with the pose every tick
    // (blended, never teleported but for a jump of 40 m), its gait from a move order kept ahead of the pose
    // at its speed (the motion plan the replica plays). Same keys as DriveNpcTo (ForgetNpcDriver).
    void DriveFormNpcTo(uint64_t key, uintptr_t record, const NpcPose &pose, float behind, float maxSpeed);
    // Playing as a human: a human NPC of that config (empty: the last one) walked natively where our
    // hidden Na'vi goes (docs/re/play_as_human.md). HumanPlayerFrame: main thread, every frame (hides
    // our Na'vi, brings the camera down).
    void SetHumanPlayer(bool on, const std::string &config, bool followOnly = false);
    // retarget switch humanplaced: the played human's server agent placed on the Na'vi every tick, with
    // no move orders (its plans churned and teleported it about once a second: docs/re/human_stutter.md).
    void SetHumanPlaced(bool on);
    // How the player's NPC moves (game/forms.h): form false puts back the human's values (move orders
    // up to 6.5 m/s, a metre behind the Na'vi). A form: its top speed, the distance its goal keeps behind
    // the Na'vi, flying (placed with the Na'vi, `hover` metres up while it is on foot; no move orders).
    void SetHumanPlayerMotion(bool form, bool flying, float maxSpeed, float behind, float hover);
    // The player's NPC is a form (not the Human.play human): tamed every tick (TameFormNpc).
    void SetHumanPlayerTame(bool tame);
    // Ground forms animated directly by the client (docs/re/creature_animation.md): their server agents placed
    // on their players every tick with no move order. Off: DriveForm's move orders.
    void SetFormDirectAnimation(bool on);
    bool FormDirectAnimation();
    // Ground forms animated by a native plan kept on their player (docs/re/creature_animation.md 6): placed on
    // the player exactly, the order's goal ahead of it, MoveComp::Stop when it stops.
    void SetFormPlanAnimation(bool on);
    bool FormPlanAnimation();
    // Pilot (docs/re/creature_animation.md 7): our form's server agent walked natively where the player's input
    // points (x, z way, m/s; main thread), never placed; the client puts the Na'vi on its replica.
    void SetFormPilot(bool on);
    bool FormPilot();
    void SetFormPilotIntent(float x, float z, float speed);
    // How the pilot's creature stops: 0 the native graceful stop (MoveComp::Stop), 1 its order let go of at once.
    void SetFormPilotStopMode(int mode);
    // Game's server thread: a form's NPC under our control and friendly (docs/design/forms.md 7): its
    // brain off (perception, behaviour tree), the DoNothing order on its record, the player's faction.
    // Cheap when already done: call it every tick (it redoes what the game undid).
    void TameFormNpc(uintptr_t agent, uintptr_t record, uintptr_t worldOwner);
    uintptr_t HumanPlayerAgent();
    // The parts the human player is made with; respawn: made again with them now (new clothes).
    void SetHumanPlayerLook(const std::vector<std::string> &parts, bool respawn);
    void RespawnHumanPlayer(); // the `s human on` human's server agent, 0 if none
    void HumanPlayerFrame();
    // Every NPC config name in the game's database, sorted (empty until it is read, in the world).
    std::vector<std::string> NpcConfigNames();
} // namespace AvatarMP::Game
