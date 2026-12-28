# Using the Bridge with MultiBot Chatless

[Client addon](https://github.com/Wishmaster117/MultiBot-Chatless)
· [Integrations](INTEGRATIONS.md) · [Access rules](SECURITY.md)

## Roster and groups

My Bots, Group, Guild, Friends and Favorites use server data to show presence and resolve bot targets.
Seeing a name in a roster does not grant permission to log that character in or out.

| Goal | Action | Result |
| --- | --- | --- |
| Bring back the bots in a group | Faction Banner → Connect | Playerbots processes eligible logins asynchronously. |
| Pause a group | Faction Banner → Disconnect | Managed bots log out and retain their group slots. |
| Remove a bot outside a Raidus layout | Group removal | Checks uninvite rights, logs out the bot and clears its slot. |
| Add a class | Creator → AddClass | Playerbots chooses from its pool, subject to class, gender and level rules. |
| Initialize bots | Creator → Auto Init | Applies to a validated target or the requester's group. |

Bulk connection changes use up to 39 other members of the actual group. A short reporting timeout
can leave a login in progress. Refresh the roster before trying again.
Raidus removal excludes humans, the leader, LFG groups, battlegrounds and battlefields.

## Combat, movement and recovery

- **Follow, stay and grind** change the bots' current orders. A new travel order can supersede an old one.
- **Attack** uses the requesting player's selected target. The server selects all eligible bots or filters by
  tank, healer, DPS, melee or ranged. DPS excludes tanks and healers. Melee and ranged describe distance roles.
- **Flee** also accepts an individual target. The server can reject an unreachable destination.
  The addon can show counts if it cannot assemble a complete list of names.
- **Group actions** cover drinking, releasing, reviving at a spirit healer and summoning.
  Release and revive are separate steps.
- **Formations and RTSC** let players select bots and manage saved positions.
  RTSC supports enable, reset, select, cancel, save, unsave and go. The game and Playerbots handle
  `/cast aedm` through the normal spell path.

## Inventory, loot and professions

Inspect bags and equipment, manage outfits, move or use items, trade, deposit into banks,
sell to vendors and use buyback. The server checks physical item details for exact operations.
If an item moves while a window is open, refresh the inventory before retrying.
Sales account for items needed by active quest objectives.

**Autogear** starts by fetching server limits. Choose defaults, a maximum quality,
an item level based on the requester's equipment or a specific target item level.
Review the plan and the optional reset choice before confirming. The server checks the plan again on apply.

Loot controls include group rolls, per-item loot rules and optional [master loot advice](CONFIGURATION.md).
Profession actions include crafting recipes, targeting a specific item and enchanting through the trade window.
For mining and herbs, see [gathering alerts](INTEGRATIONS.md#multibot-chatless-gathering-alerts).

## Quests and characters

- Accept quests, talk to NPCs, use quest objects, abandon quests and select rewards.
  The server reports whether Playerbots chooses rewards automatically.
  [Quest tracking](INTEGRATIONS.md#questie-335) is available separately.
- Inspect skills, reputation, emblems, PvP statistics and spells. Apply talents, specializations and glyphs.
  Spellbook controls include casting and managing ignored spells
  through `IGNORE` and `ALLOW`.
- **Hunter pets** support stance, attack, follow, stay, tame and rename.
  **Dismiss** temporarily stores the pet. **Call** brings it back and restores the pet strategy
  if the Bridge disabled it. **Abandon permanently removes the pet.**
- **Warlock stones** report the actual main-hand enchant. Switching stones can create a missing stone
  before applying it. Turning a stone off preserves unrelated temporary enchants.
- SelfBot has separate state, strategy and action requests. Its permissions differ from those of ordinary bots.

## Chat behaviour

Automated UI refreshes use structured messages where supported. Players can still type
`who`, `co ?`, `nc ?` and `ss ?` manually. Native Playerbots feedback may still appear.

**Maintenance note** — Native trade can emit an `=== Inventory ===` whisper dump.
The client filter uses trade-partner detection as well as explicit activation. Removing that fallback
previously brought the dump back. Instrument real trade timing and test both paths before changing the filter.
This filter is independent of the legacy command transport.
