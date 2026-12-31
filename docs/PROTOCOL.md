# MBOT protocol

[Server implementation](../src/MultiBotBridge.cpp) · [Client transport][client] · [Access rules](SECURITY.md)

## Transport

Use addon prefix `MBOT`. The examples below show the message body passed to `SendAddonMessage`.
On the wire the prefix and a tab precede that body. The 255-byte budget includes those five bytes.
Count bytes after escaping. The opcode is limited to 24 bytes and request type to 32 bytes.

Separate fields with `~`. In encoded text fields escape percent, tilde, carriage return and newline
as `%25`, `%7E`, `%0D` and `%0A`. Split fields before decoding. Preserve empty fields.
Use nonempty request tokens up to 64 bytes with letters, digits, hyphens, underscores, dots or colons.

MultiBot Chatless normally sends to `RAID` or `PARTY` when grouped and whispers itself when solo.
It always sends gathering preferences by self-whisper.

## Start a session

1. Send `HELLO~1`. Expect `HELLO_ACK~1~mod-multibot-bridge`.
2. On `CAPS_BEGIN`, start a fresh capability set. Combine the comma-separated entries
   in every `CAPS` packet and publish the set on `CAPS_END`.
3. Read `QUEST_REWARD_POLICY~AUTO` or `QUEST_REWARD_POLICY~MANUAL` for reward handling.
4. To check transport, send `PING~probe1` and expect `PONG~probe1`.

`GET` reads data and `RUN` requests specific actions. Check the relevant capability and correlate
responses with the request token. Server permissions still apply. The generic error layout is
`ERR~opcode~requestType~token~reason`. Invalid identifying fields can be empty.

## Automatic group reconnect

Require `BOT_AUTO_CONNECT_V1`, `BOT_TARGET_RESOLVE_V1` and `BOT_LIFECYCLE_V1` after capability negotiation.

1. Send `GET~BOT_AUTO_RESOLVE~Mira~r1`. The usual `BOT_TARGET_RESOLVE` reply returns
   `ERR` with `NOT_ALLOWED` for ineligible targets.
2. For an eligible offline member who is still in the group and available, use the returned GUID
   and a fresh token, for example `RUN~BOT_AUTO_CONNECT~42~c1`. The reply uses `BOT_LIFECYCLE`
   with action `CONNECT`. The server rechecks group membership and eligibility before login.

Both requests share the existing lifecycle limits. Skip automatic reconnect when support is missing.
Reserve `BOT_TARGET_RESOLVE` and `BOT_CONNECT` requests for explicit actions.

## Quest progress

The following examples use a bot named Mira. Use the actual bot name and your own tokens.

```text
GET~QUEST_PROGRESS~Mira~q1
GET~QUEST_PROGRESS~Mira~q2~WATCH
GET~QUEST_PROGRESS~Mira~q2~UNWATCH
```

The first line requests one snapshot. The second subscribes and returns an initial snapshot.
The third cancels the subscription. Send `WATCH` only with `QUEST_PROGRESS_PUSH_V1`.
Renew before 180 seconds. For `UNWATCH`, keep the token from the **last successful WATCH**.
Replace it only after receiving the complete initial snapshot for a successful renewal.
Pushed snapshots use separate server-generated tokens. They do not renew the watch.

For example, if the server accepts `WATCH` with `q2` and rejects a renewal with `q3` due to
`RATE_LIMIT`, the original subscription keeps its expiry time. Use `q2` to cancel it while it is active.

| Message | Fields after the opcode, in order |
| --- | --- |
| `QUEST_PROGRESS_BEGIN` | Encoded bot name, token, bot GUID |
| `QUEST_PROGRESS_QUEST` | Encoded bot name, token, quest ID, status (`I` incomplete, `C` complete, `F` failed) |
| `QUEST_PROGRESS_OBJECTIVE` | Encoded bot, token, quest ID, type, slot, ID, current, required, optional flag |
| `QUEST_PROGRESS_END` | Encoded bot name, token, optional `NO_BOT` |

The reputation flag is 1 when the required standing is reached and 0 otherwise.
Objective types are `m` creature, `o` game object, `i` item, `g` copper, `p` player kills,
`e` exploration or event and `r` reputation. Slots start at one. Payment progress is capped at the required amount.

Assemble a snapshot by bot and token. Replace displayed state only after the matching end marker.
An inaccessible target can produce an end marker with `NO_BOT` and no begin marker.
Handle `DISABLED` by falling back to individual reads. On `RATE_LIMIT`, [back off](SECURITY.md#quest-progress-limits).
A successful `UNWATCH` sends no snapshot or acknowledgement.

## Gathering alerts

`GATHERING_ALERTS_V1` advertises protocol support even when server scans are off.
Send `GATHERING_PREFS_SET~3` for both professions. Other masks are `0` off, `1` mining and `2` herbalism.
`GATHERING_PREFS_ACK` contains the mask or `OFF` if the server disabled scans.
The latest valid choice applies immediately. Replies, including errors, are limited to one every
250 ms per character. Rapid changes can share a final acknowledgement.

`GATHERING_ALERT` carries these fields in order.

```text
bot~objectEntry~skillId~yards~direction~zoneId~x~y~resourceName~zoneName
```

Decode the bot, resource and zone names. Divide X and Y by ten for percentages.
Directions run counterclockwise from 0 (north) through 7 (northeast).
The server tries English names if localized text exceeds the packet budget and skips the alert if it still cannot fit.

## Group action results

For a role-scoped flee order, collect individual results before using the final totals.
The last field of each item is `OK` or `ERR`. If names are incomplete, display the counts only.

```text
FLEE_ORDER_ITEM~token~audience~encodedBotName~status
FLEE_ORDER_ACK~token~audience~matched~succeeded~failed~reason
```

## Capability reference

This list follows `SendCapabilitiesPackets`. The server includes `LM_ADVICE_V1` and
`QUEST_PROGRESS_PUSH_V1` only when their respective [settings](CONFIGURATION.md) are enabled.
Use the negotiated set for the current session.

### State and strategy

- `STATE_FRAMING_V1`
- `STRATEGY_MUTATION_V1`
- `SELF_BOT_V1`
- `SELF_STRATEGY_V1`
- `SELF_ACTION_V1`

### Roster and Creator

- `ALT_ROSTER_V1`
- `BOT_LIFECYCLE_V1`
- `BOT_AUTO_CONNECT_V1`
- `BOT_GROUP_REMOVE_V1`
- `BOT_GROUP_LIFECYCLE_V1`
- `CREATOR_ADDCLASS_V1`
- `CREATOR_INIT_AUTO_V1`
- `CREATOR_INIT_AUTO_FEEDBACK_V1`
- `BOT_TARGET_RESOLVE_V1`

### Orders and formations

- `FOLLOW_ORDER_V1`
- `STAY_ORDER_V1`
- `GRIND_ORDER_V1`
- `ATTACK_ORDER_V1`
- `FLEE_ORDER_V1`
- `GROUP_ACTION_V1`
- `FORMATION_V1`
- `RTSC_ORDER_V1`

### Maintenance and recovery

- `BOT_RESET_V1`
- `BOT_MAINTENANCE_V1`
- `BOT_WIPE_V1`
- `BOT_SUMMON_V1`
- `BOT_RELEASE_V1`

### Quests

- `QUEST_ABANDON_V1`
- `QUEST_PROGRESS_V1`
- `QUEST_PROGRESS_PUSH_V1`
- `QUEST_ABANDON_TARGET_V1`
- `QUEST_ACCEPT_ALL_V1`
- `QUEST_TALK_V1`
- `QUEST_GAMEOBJECT_USE_V1`
- `QUEST_REWARD_V1`
- `QUEST_REWARD_POLICY_V1`

### Inventory and outfits

- `OUTFIT_V1`
- `OUTFIT_FRAMING_V1`
- `INVENTORY_V1`
- `EQUIP_OBSERVE_V1`
- `EQUIP_EVENTS_V1`
- `INVENTORY_EXACT_V1`
- `INVENTORY_V2`
- `INVENTORY_OPEN_V1`

### Item operations

- `ITEM_MOVE_V1`
- `ITEM_TRADE_V2`
- `ITEM_DEPOSIT_EXACT_V1`
- `ITEM_EQUIP_V1`
- `ITEM_UNEQUIP_V1`
- `ITEM_DESTROY_V1`
- `ITEM_USE_V1`
- `ITEM_SELL_SINGLE_V2`
- `VENDOR_BUYBACK_V1`
- `INVENTORY_BULK_SELL_V2`

### Loot and professions

- `GATHERING_ALERTS_V1`
- `LOOT_RULE_ITEM_V1`
- `CRAFT_RECIPE_TARGET_V1`
- `GROUP_ROLL_V1`
- `ENCHANT_TRADE_V1`
- `LM_ADVICE_V1`

### Talents, spells and class controls

- `TALENT_APPLY_V1`
- `TALENT_SPEC_APPLY_V1`
- `TALENT_SPEC_MATCH_V1` — optional exact rank comparison for local visible bots.

A capable client may request `GET~TALENT_SPEC_LIST_V2~<bot>~<token>`.
The existing BEGIN, CURRENT, ITEM and END frames retain their field layouts.
Before END, the server sends
`TALENT_SPEC_MATCH~<bot>~<token>~<slot>~<catalogueMask>~<evaluatedMask>~<matchMask>`.
Masks are unsigned decimal numbers (bits 0–30 represent profile indices).
A bit in evaluatedMask means that the template and active rank snapshot were
comparable; a bit in matchMask is a full TalentID/rank match. Multiple bits are
legitimate equivalent talent layouts, not proof of profile provenance or glyph identity.
A missing or inconsistent match frame must not be interpreted as no match.
A zero match mask with complete nonempty evaluated catalogue means no premade
talent layout matches. With unavailable templates the result is indeterminate.
V2 is rate-limited, read-only and requires a local visible bot; no automatic
fallback to V1 after a V2 denial. The legacy list and apply wire formats remain unchanged.
- `GLYPH_EQUIP_V1`
- `HUNTER_PET_CONTROL_V1`
- `HUNTER_PET_MANAGE_V1`
- `HUNTER_PET_LIFECYCLE_V1`
- `AUTOGEAR_OPTIONS_V1`
- `SPELLBOOK_CAST_V1`
- `SPELLBOOK_IGNORE_V1`
- `WARLOCK_STONE_STATE_V1`

[client]: https://github.com/Wishmaster117/MultiBot-Chatless/blob/main/Core/MultiBotComm.lua
