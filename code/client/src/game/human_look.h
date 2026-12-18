#pragma once

#include "shared/features/player/player_data.h"

#include <cstdint>
#include <string>
#include <vector>

// Modular human looks (docs/re/human_looks.md): a human NPC's visual is built once, from the list of
// gear graph objects at clientAgent+0xAE8 (body, mask, lower body, upper body skin, upper body
// clothes, hair...). A look registered for an entity replaces that list right before the game builds
// the visual, so the game draws our combination itself.
namespace AvatarMP::Game {
    struct EntityGuid {
        uint64_t lo = 0;
        uint64_t hi = 0;
        bool operator==(const EntityGuid &other) const {
            return lo == other.lo && hi == other.hi;
        }
    };

    // The entity GUID of an agent (server or client: the same entity has the same GUID on both).
    bool ReadEntityGuid(uintptr_t agent, EntityGuid *out);

    // Full graph paths, or short names: "g_rst_lowerbody_02" -> "blue/graph objects/gear/g_rst_lowerbody_02.mgraphobject+d".
    // The human body ("human_character_01", "+root+d") goes first when the list has none.
    std::vector<std::string> ExpandLookParts(const std::vector<std::string> &parts);

    // The look the next build of that entity's visual uses (empty parts: forget it). Hooks on first use.
    bool SetEntityLook(const EntityGuid &guid, const std::vector<std::string> &parts);

    // The client agent whose visual was last built with a registered look for that entity, or 0.
    uintptr_t BuiltAgentOfEntity(const EntityGuid &guid);

    // The parts a creator can offer, by kind, read from the variant tables the game has loaded
    // (memory scan, a second or so; male parts only). Kinds: "skin" (g_rst_upperbody_NN_<tone>_m),
    // "top", "bottom", "mask", "hair". Short names.
    struct LookCatalog {
        std::vector<std::string> skin, top, bottom, mask, hair;
    };
    LookCatalog ScanLookCatalog();
    // The heads the game's human outfits wear (male; hmn_head_*, the named characters' cus_*_head):
    // for the creator's head choice. Empty before the outfits are walked (game/clothes_catalog.h).
    std::vector<std::string> LookCatalogHeads();

    // Play as a human wearing these parts (short names, ExpandLookParts): any human of ours goes, a
    // new one is spawned with the look and follows us (the retarget, docs/re/play_as_human.md 11).
    // Runs as a live console sequence. StopHumanPlayer: back to the Na'vi.
    void PlayHumanWithLook(const std::vector<std::string> &parts);
    void StopHumanPlayer();
    // PollFrame: the human played before a module reload, made again once in the world (Keep::Slot::HumanParts).
    void RestoreHumanAfterReload();
    // The attach script's outcome (console humanlook): the look built; or it was not built in time, its
    // new parts are left out of the lists from now on and the last look that built is worn again.
    void HumanLookBuilt();
    std::string HumanLookFailed();
    // A form (game/forms.h) takes over: the human is no longer ours to stop (its follow and NPC are the
    // form's now). True when a human was played.
    bool ReleaseHumanForForm();
    // The human's NPC config while one is played (Human.play), else "": what other players are shown,
    // dressed with GetLocalHumanLook (game/forms.cpp, docs/design/forms.md 11).
    std::string PlayedHumanConfig();
    // The parts of the human played (Human.play), as sent to the others (PlayerEntity::humanLook); empty
    // when none is played. Any thread.
    Shared::Entities::PlayerHumanLook GetLocalHumanLook();
    // The parts of a replicated look this game knows (its loaded variant tables, ScanLookCatalog, scanned
    // once on first use and again, rarely, while names stay unknown), in order. Main thread.
    std::vector<std::string> KnownLookParts(const Shared::Entities::PlayerHumanLook &look);

    // The graph list an agent's visual is (or will be) built from.
    std::vector<std::string> ReadAgentLookParts(uintptr_t clientAgent);
} // namespace AvatarMP::Game
