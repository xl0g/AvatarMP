#pragma once

#include "server_world.h"

#include "shared/features/player/player_data.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace AvatarMP::Game {
    // Remote players shown with the game's own player character (docs/re/remote_player.md): for
    // each one, a player agent made on the game's in-process server from a client object of our
    // own. Its replica on this client is placed on the player's pose and animated with the
    // player's animation variables.

    // Our characters' entity GUIDs: this tag, then the character's index. An index is never reused
    // (docs/re/guest_disconnect.md 2.1): a departed character's GUID may still be known somewhere.
    constexpr uint64_t kCharacterGuidTag = 0x415641544152504DULL;

    // Client side: hooks the per-agent animation update (placing and animating the replicas, and
    // reading the local player's variables).
    bool InitNativePlayers();

    // --- Remote players' native characters. When one is made and when it goes is decided by the
    // PlayerService (features/player); these are the native steps and the per-tick drive of the
    // characters it has. Game's server thread only, unless said otherwise. ---

    enum class MakeResult : uint8_t {
        Made,
        NotReady, // our own game client is not in game yet: nothing was made, try again later
        Broken,   // the game may hold a half-made character: no more tries
    };
    struct MadeCharacter {
        uintptr_t agent      = 0;
        uintptr_t client     = 0; // its fake RServer_Client
        uintptr_t world      = 0;
        uintptr_t realClient = 0; // our own game client when it was made (the native context)
        uintptr_t ownLogin   = 0; // the login data its constructor made for it
        bool shared          = true; // fell back to sharing the real player's character data
    };
    // A neutral character (docs/re/neutral_character.md), dressed in look before it enters the world.
    MakeResult MakeCharacter(uintptr_t worldOwner, uint64_t index, const float *position, float heading, const Shared::Entities::PlayerLook *look, MadeCharacter &out);
    // Our own game client (mgr+0x10) now, or 0.
    uintptr_t RealGameClient(uintptr_t worldOwner);
    // Which player a character's replica shows (its GUID's index), for the client side.
    void SetCharacterPlayer(uint64_t index, uint64_t playerId);
    // Every pointer kept for a character and its replica, here and in the other remote-player
    // modules (pvp, mounts, appearance, guest requests, movement, weapons), forgotten before its
    // native leave (docs/re/guest_disconnect.md 2.1). Its mount is put away (native: false when the
    // game session it belonged to is gone: only our records are dropped). Returns a short report.
    std::string ForgetCharacter(uint64_t playerId, uint64_t index, uintptr_t agent, bool native);
    // A live character's look changed the co-op way: returns the report; given is what it wears now
    // (a gender change goes alone first, the items on the next change).
    std::string ChangeLook(uint64_t index, uint64_t playerId, uintptr_t agent, bool ownData, const Shared::Entities::PlayerLook &previous, const Shared::Entities::PlayerLook &wanted, Shared::Entities::PlayerLook &given);
    // What a character wears on our server and on our client's replica, slot by slot, traced.
    void CheckWorn(uint64_t index, uint64_t playerId, uintptr_t agent, const Shared::Entities::PlayerLook &wanted);

    // Every server tick: our own character (actions, loadout, look, PvP) and the characters the
    // PlayerService has, moved to their player's pose; their mounts.
    struct NativeCharacter {
        uint64_t playerId;
        uint64_t index;
        uintptr_t agent;
        // Mounted natively: its movement is the mount adapter's (features/player/player_mount.h).
        bool mountDriven = false;
    };
    void ProcessNativePlayers(uintptr_t worldOwner, const std::vector<NativeCharacter> &characters);
    // Main thread: the agents the animation update ran for in the last 2 s (the client's animated
    // world) within radius of a point, by NPC config (core/live_console.h census).
    std::string AnimatedCensus(const float *around, float radius);
    // An agent some update ran for (the census's other sources: ClientNPCController::Update).
    void NoteAnimatedAgent(uintptr_t agent);
    // Main thread: the nearest client agent of an NPC config animated lately, or 0.
    uintptr_t NearestAnimated(const std::string &config, const float *around, size_t rank = 0);
    // The client agent (animated lately) of the server agent's entity, other than `except`: 0 if none.
    uintptr_t AnimatedAgentOfEntity(uintptr_t serverAgent, uintptr_t except);
    // Main thread: a client agent's animation graph asked into a named state (docs/re/actions.md 2.2).
    bool RequestClientAnimState(uintptr_t agent, const std::string &name);
    // Any thread: the characters of the last ProcessNativePlayers (core/live_console.h).
    std::vector<NativeCharacter> LastNativeCharacters();

    // Any thread: the remote players' shown poses, every frame (movement only: which players have a
    // character is the PlayerService's, from replication).
    void SetNativePoses(const RemotePlayerPose *poses, size_t count);
    bool PoseOfPlayer(uint64_t playerId, RemotePlayerPose &pose);
    // Any thread: the player's mount as their own game reports it (SetNativeMounts).
    bool OwnerMountOf(uint64_t playerId, Shared::Entities::PlayerMount &out);
    // The player's client replica as last drawn (0 if never), and how long ago (ms).
    uintptr_t ReplicaOfPlayer(uint64_t playerId, uint64_t *ageMs);

    // The local player's animation variables, encoded for AnimationState: those changed since the
    // last call, or all of them. Empty when there is nothing to send.
    std::string CaptureLocalAnimation(bool all);

    // Looks (shared/features/player/player_data.h, appearance.h). Our character's gender and face as it
    // has them now (false until known), for the editor; the look chosen in the editor, worn by our
    // own character on the next server tick; and the remote players' looks, for their characters.
    bool GetLocalLook(Shared::Entities::PlayerLook &look);
    void SetMyLook(const Shared::Entities::PlayerLook &look);
    // Weapons (weapons.h): ours as the game has it now, and the remote players' for their characters.
    bool GetLocalWeapon(Shared::Entities::PlayerWeapon &weapon);
    // Items (16-byte item type GUIDs, counts) put in our own inventory on the next server tick.
    // Whether our own player is in the world (the game's client in its in-game state).
    bool IsLocalInWorld();
    // From the server: 1 teleport to position/heading, 2 heal, 3 revive (or heal when alive).
    void QueueLocalAction(int kind, const float *position, float heading);
    // The server's spawn point (x, y, z, heading): our player is put there on entering the world.
    void SetServerSpawn(bool has, const float *spawn);
    // The weapons the server gives on entering the world (GameRules), by item name.
    void SetServerLoadout(std::vector<std::string> items);
    void GiveToMe(const std::vector<std::pair<std::string, int>> &items);
    // The remote players' mounts (mounts.h), for their characters.
    // The remote players' health (PvP: their characters show it).
    void SetNativeHealths(std::vector<std::pair<uint64_t, float>> healths);
    void SetNativeMounts(std::vector<std::pair<uint64_t, Shared::Entities::PlayerMount>> mounts);
    void SetNativeWeapons(std::vector<std::pair<uint64_t, Shared::Entities::PlayerWeapon>> weapons);

    // A remote player's animation variables, applied to their character a little later, in step
    // with their pose (which is shown delayed too).
    void ApplyRemoteAnimation(uint64_t playerId, const std::string &data);
} // namespace AvatarMP::Game
