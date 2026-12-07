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
same GUID). The client's are what the character draws with, and only when the item is put on: after
writing them, the worn item is unequipped and equipped again on the server agent (inventory vtable
`+0x60` then `+0x58`, `(inv, item, 1)`), and the replica reads the new colours (confirmed in game: hair
red, skin violet).

Code: `game/customization.{h,cpp}`; console `slotcolor <slot> [i r g b]`, `s reequip <slot>`,
`slotcolors restore`; F5 studio, "Character colours".

Edits change the item type, so every character wearing that item on this game. Per-player colours in
multiplayer need each player's colours carried by an item nobody else wears (open).
