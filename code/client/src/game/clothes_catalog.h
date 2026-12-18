#pragma once

#include <string>
#include <vector>

// Every outfit the game's human NPCs can wear (docs/re/human_clothes_catalog.md 2): each human NPC
// config's look graph loaded with the game's own tree loader, walked, and written to
// AvatarMP/human_catalog.json. Main thread: one root graph per frame.
namespace AvatarMP::Game {
    // Console `clothes`: starts the walk (world loaded); a line saying what happens.
    std::string StartClothesCatalog();
    // Progress, or the result of the last walk.
    std::string ClothesCatalogStatus();
    // PollFrame: the next root, while a walk runs; a first walk once the world is loaded.
    void ClothesCatalogFrame();
    // For the character creator, from the last walk ("" or empty before it): every human outfit, as
    // {"outfits":[{"name","configs","slots":[{"p":probability,"opt":bool,"v":[{"part","eth":[tones]}]}]}]},
    // and every part an outfit can draw (short graph names, as Human.play takes them).
    std::string HumanOutfitsJson();
    std::vector<std::string> CatalogParts();
    // The whole outfit of the game's human NPC that wears this piece, as the game puts it together
    // (its graph's slots: clothes, head, hair, mask), the variant of the skin tone where it has one.
    // Empty: no walked outfit draws that piece.
    std::vector<std::string> OutfitPartsFor(const std::string &piece, const std::string &tone);
} // namespace AvatarMP::Game
