# Inventory, harvesting, food, crafting

Status: design, 2026-12-08. Nothing here is built yet. The game side is being measured
(`docs/re/harvest_food_craft.md`, the `inventory add:` and `entity state:` trace lines).

## Goal

Our own inventory, like the character creator: the server owns what every player has, a page of ours
shows it, and the game only draws and animates. The game's inventory is tied to its single-player save,
quests and progression; sharing it between players is not worth it and we do not understand all of it.

## What the server owns, what the client does

| Server (authoritative, saved) | Client |
|---|---|
| Every player's items and quantities, money | The inventory page (CEF, like `/character`) |
| What is equipped (weapon, gear): others see it | Wearing what the server says (existing `Character` natives) |
| Harvest nodes: harvested for everyone, regrowth timer | Harvest animation, the plant's look (harvested or not) |
| Recipes: checks ingredients, takes them, gives the result | Crafting and cooking animations |
| Food effects: heal, buffs, their duration | Eating animation, the health change the server asks for |
| Loot of carcasses and crates | Loot animation |
| Drops on the ground, trades between players | Drawing dropped items |

Rule: **the client asks, the server decides.** A client message is a request ("I harvested node X",
"craft recipe Y", "eat item Z"); the server checks it (distance to the node, node not already
harvested, ingredients owned, rate) and answers with the new state. Nothing a client sends is trusted
as a fact.

## Where it lives

- **A JS resource `inventory`** (server and client), like `roleplay`: item definitions, recipes, nodes,
  rules and storage (`node:sqlite`, `inventory.db`). Server owners change content without rebuilding.
- **Natives in the client** (C++, `script_natives.cpp`) for what only the game can do: the harvest
  event, stopping the game's own item grants, marking a plant harvested, playing an animation, setting
  health, giving the game a visual item to hold or wear.
- **Natives in the server** only where the tick or the world module is needed (world NPC loot).

## Data

```
items      (account, slot, item, count, data JSON)   -- one row per stack; slot = page position
equipment  (account, slot, item, data JSON)          -- weapon, bow, gear slots
nodes      (node, harvested_at, by)                  -- harvested nodes and when they grow back
```

Item definitions are a table in the resource, keyed by the game's instance name (so the game's icon,
name and model can be reused): `{ id: "item_food_...", kind: "food", stack: 20, weight: 0.2,
effects: {...} }`. Our own items without a game counterpart are allowed (icon of ours, no model).

## Flows

### Harvest
1. The game runs its own harvest on the client (animation, minigame).
2. A client hook sees "local player harvested entity X" and **stops the game's grant** (no item in the
   game's inventory). It sends `inv:harvest {node: uid, quality}`.
3. The server checks the node (known, near the player's last position, not harvested), picks the
   yield from its table, adds the items, marks the node harvested with a regrowth time, and tells
   everyone near: the plant is shown harvested on their game (entity-state bit, or our own marker).
4. On regrowth the server clears it for everyone. A joining player gets the harvested nodes near them.

Open: which hook gives "harvested entity X" and the quality; whether entity uids are the same on every
client (the entity-state trace says static level entities share uids); how to show a plant harvested on
another client.

### Eat
Page or quick key → `inv:use {slot}` → the server checks the item, takes one, answers `inv:effect`
(heal amount, buff, duration) → the client plays the eating animation and changes its health through
the native the PvP code already uses. Buffs are timers on the server.

### Craft and cook
`inv:craft {recipe}` → the server checks the ingredients (and that a fire or a workbench is near for
the recipes that need one), takes them, gives the result. The game's recipes can seed the table.

### Equip
`inv:equip {slot}` → the server moves the item to equipment and tells everyone, as looks are told
today; every client wears it on that player's character. Weapons and ammo go the same way: the game's
inventory gets the weapon only while it is equipped, ammo counts are the server's.

### Death
Configurable in the resource: keep everything (default), or drop the pouch as a loot bag at the body.

## Game's inventory meanwhile

The local player's game inventory stays as the game loads it, minus what we stop. Grants we do not
stop yet (quest rewards, pickups we have not mapped) are logged (`inventory add:` with the reason) so
they can be mapped one by one. Later: empty the game's material and food pouches at join so nothing
from the single-player save shows.

## Steps

1. Measure: harvest, pickup, eat, cook, craft in game with the `inventory add:` and `entity state:`
   traces, and the static notes. Find the harvest hook and the grant to stop.
2. Server resource: definitions, storage, `inv:*` messages with checks, an admin `/give`.
3. Inventory page: list, stacks, use, drop, equip. Opened with a key, like the creator.
4. Harvest end to end with shared nodes.
5. Food with effects.
6. Crafting and cooking.
7. Loot (carcasses, world NPCs killed by `World.spawnNpc`), drops, trades.
