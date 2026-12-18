#pragma once

#include <v8.h>

// The game's own building blocks for client scripts (resources' client/*.js), as globals:
//   Character.isReady()            in the world, and web views can be made (Web.createView)
//   Character.getCatalog()         the Na'vi's customization groups: [{slot, name, outfit, items: [{id, label}]}]
//   Character.getLook()            {known, male, face[18], chosen: {slot: item id}}
//   Character.setLook(look, share) worn at once; share (default true): kept and sent to everyone else
//   Character.setForm(name, {flying, scale}?)  play an NPC config (or "amp", "hexapede", "banshee"...) instead of
//                                  the Na'vi; null: the Na'vi (docs/design/forms.md). Character.getForm(): its name or null
//   Character.getEmotes()          the game's emotes: [{n, name, image, category}]
//   Character.playEmote(name | n, {loop}?)  play one (moving stops it); everyone sees it. Character.stopEmote()
//   Human.getParts()               the human parts the game has loaded: {skin, top, bottom, mask, hair, head}
//   Human.play(parts)              play as a human wearing these parts (docs/re/human_looks.md)
//   Human.stop()                   back to the Na'vi
//   Human.isPlaying()
//   Camera.portrait(on, {distance, height, side, look, orbit}?)  a camera facing the player (a creator's
//                                  view): look = height aimed at, orbit = radians around them; again to move it
//   Hud.setVisible(on) / Hud.isVisible()  the game's whole HUD: compass, bars, tutorials, notifications
//   Hud.setPiece(name, enabled)           one piece of it ("Compass", "Tutorials", "QuestTracker"...)
//   Hud.setNotification(type, enabled)    one kind of popup ("RecipeUnlocked", "SkillPointIncrease", "ItemReceived"...);
//                                         setVisible(false) turns off those the HUD flag does not cover
// What a server does with them (character creation, identities, saving) is the resource's: see
// resources/roleplay.
namespace AvatarMP::Core::ScriptNatives {
    void Register(v8::Isolate *isolate, v8::Local<v8::Context> context);
} // namespace AvatarMP::Core::ScriptNatives
