#pragma once

#include "shared/features/player/player_data.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Forms (docs/design/forms.md): a player plays any NPC config of the game instead of their Na'vi, a
// creature, an AMP suit, an aircraft or a human. The form is an NPC spawned on the game's in-process
// server by the human player machinery (game/server_world.h SetHumanPlayer), placed with the player every
// tick and animated by native move orders kept ahead of it (ground) or kept on the Na'vi (flying), and its client replica laid over the hidden Na'vi
// every frame (game/retarget.h SetFormFollow). Humanoid human configs take the human path as it is
// (bone retarget of the arms, the weapon in hand); every other form plays its own animation.
// Other players' forms come replicated (Shared::Entities::PlayerForm): each game spawns that config for
// them and lays it over their hidden character.
namespace AvatarMP::Game {
    struct FormSpec {
        std::string config;
        bool humanoid = false; // a human: the human path (bone retarget, weapon in hand)
        bool flying   = false; // flies with the Na'vi: no ground move orders
        // The local player's collision capsule, as ratios of the Na'vi's (stand and crouch alike).
        float capsuleHeight = 1.0f, capsuleRadius = 1.0f;
        // The third-person camera, as ratios of the game's distance, anchor height and shoulder offset.
        float cameraDistance = 1.0f, cameraHeight = 1.0f, cameraShoulder = 1.0f;
        // Non-humanoid forms: the camera from the replica's drawn height once read (the ratios above
        // until then, or when it cannot be read); off when a scale is given by hand.
        bool cameraFromSize = true;
        float maxSpeed = 12.0f; // m/s, its move orders' top speed (the placement makes up the rest)
        float behind   = 1.5f;  // m: its server agent kept that far behind the Na'vi on its way (its body's size)
        float hover    = 0.0f;  // m above the Na'vi while the Na'vi is on foot (flying forms)
    };
    // What the game knows of a config (name heuristics, docs/design/forms.md 2), flying forced on (1),
    // off (0) or by kind (-1); scale > 0 sets the capsule and camera size factor by hand.
    FormSpec FormSpecFor(const std::string &config, int flying, float scale);
    // A short name ("hexapede", "amp", "samson"...) or a config name, to the config name; empty when it
    // names none (the config database read in the world is checked when it is there).
    std::string ResolveFormConfig(const std::string &name);

    // --- The local player (main thread) ---
    // Play this form (a line saying what happens): any human or form of ours goes first.
    std::string PlayForm(const std::string &name, int flying, float scale);
    // Back to the Na'vi (nothing when no form is played).
    void StopForm();
    bool FormActive();
    // The config played ("" for the Na'vi), what is sent to the others.
    std::string CurrentFormConfig();
    Shared::Entities::PlayerForm GetLocalForm();
    // The human (Human.play) takes over from a form: the form's follow, capsule and camera let go; true
    // when a form was played (the human NPC is then made again with the human's config).
    bool YieldFormToHuman();
    // Every frame: attaches the form once its replica is built, keeps it attached; the remote forms'
    // replicas found and the players' own characters hidden under them.
    void FormsFrame();
    // The console's `form` with no argument.
    std::vector<std::string> FormsInfo();

    // --- Remote players ---
    // Main thread, every frame: the other players' forms as replicated (checked here).
    void SetNativeForms(std::vector<std::pair<uint64_t, Shared::Entities::PlayerForm>> forms);
    // The same with each player's Human.play clothes (PlayerEntity::humanLook): a humanoid form of a player
    // with a look is built wearing it (the names this game knows only: KnownLookParts, else its own
    // look), made again when the look changes. The overload above: no looks.
    void SetNativeForms(std::vector<std::pair<uint64_t, Shared::Entities::PlayerForm>> forms, std::vector<std::pair<uint64_t, Shared::Entities::PlayerHumanLook>> humanLooks);
    // A replicated form made safe: a terminated name of [a-z0-9_'] that names a known config, or emptied.
    bool SanitizeForm(Shared::Entities::PlayerForm &form);

    // --- Game's server thread ---
    // Every tick: the remote players' form NPCs spawned, driven to their pose and despawned.
    void FormsServerTick(uintptr_t worldOwner);
    // A flying form's server agent at its place this tick (placed by the caller): its flight state.
    void DriveFormFlight(uintptr_t agent, const float at[3], float heading);

    // --- The animation update hook (game/player_clone.cpp), before and after an agent's update ---
    void FormsBeforeUpdate(uintptr_t agent);
    void FormsAfterUpdate(uintptr_t agent);
} // namespace AvatarMP::Game
