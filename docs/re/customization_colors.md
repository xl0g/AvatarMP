# Customization colours (hair, eyes, skin, paint)

Colour features are items (kind 11, pouch 9) worn in equipment slots 17 eye colour, 19 hair colour,
21 skin colour, 24 paint colours. Their colours live on the item type, not in a texture:

- `itemType+0x1A8` customization data (0x60 bytes, vtable `0x146456EC0`, read by `0x144459F90`, its
  slot data by `0x1440DBBE0`: kind 1 texture, 2 colour, 3 flag, 4 audio switch, 5 texture + colour);
- `+0x30` myTextureData, `+0x38` myExtraTextureData;
- `+0x40` **myColorData2**: 4 x RGB float, then a u16 (0x34 bytes, read by `0x14403F490`);
- `+0x48` **myColorRoughness**: 4 floats.

Measured: hair_color_013_rnf (0.078 0.067 0.059), (0.031 0.027 0.020), (0.055 0.047 0.035), 0;
eye_color_009 alternates a dark and an iris colour; skin_color_006 two colours.

The client and the server realm each have their own item type objects (different pointers for the
same GUID). The client's are what a character reads, and only when it puts the item on: each wearer keeps
its own copy in a small reflected array, `{vtable 0x148E220A0, entries*, u32 count, u32 capacity}` (0x20
bytes, general heap), entries `{u32 slot, 4 x RGB}` (0x34 bytes; seen: slots 17, 19, 21, 24, 29 in that
order). The shaders read that copy: writing it changes the character at once (confirmed: hair green, then
orange while running). No pointer to the array from the agent was found (it looks like a graph variable):
`RefreshWorn` finds the arrays by vtable (a memory scan, 3 ms a frame on the main thread, ~4 s in all) and
patches each entry whose slot matches a changed item and whose colours are the item's before (the game's
or any we wrote), then keeps the arrays for the next edits.

Wearing the item again (inventory vtable `+0x60` then `+0x58` on the server agent) also works, but restarts
the character's idle animation: kept only as `s reequipforce <slot>`.

Code: `game/customization.{h,cpp}`; console `slotcolor <slot> [i r g b]`, `reequip` (refresh), `s reequipforce <slot>`,
`slotcolors restore`; F5 studio, "Character colours".

Edits change the item type, so every character wearing that item on this game.

## Multiplayer (resources/roleplay)

Scripts get `Character.getItemColors(item)` ({colors, original}) and `Character.setItemColors(item,
colors | null)`: the client item type found by GUID in the client realm's database
(`*(*(base+0x98ADBB8)+0x218)`, same lookup `0x1423C0630`), written, and the wearers' copies patched (RefreshWorn).

The roleplay server gives each player with custom colours a carrier per slot, an item of that slot no
other online player wears (10 eye colours, 8 skin colours, 65 hair colours), wears the character with its
carriers in place of its picks, and sends every client `rp:colors` {carrier: colours}. Clients write the
table and give items dropped from it their game colours back. More players with custom colours than
carriers: the extra ones show their pick's own colour.

## Respawn

A respawn colours the character from the game's own profile: its skin and eye colours are the profile's,
not the worn items' (measured: skin 0.463 0.800 0.686 in the copy while the worn skin_color_001 holds
0.420 0.596 0.678), and the game writes the copies again for a while after. Wearing the colour features
again (inventory unequip + equip on the server agent) makes the copies the worn items' again: the client
does it 1, 4, 10 and 20 s after our character lives again (`CustomizationServerTick`). Verified in game.
