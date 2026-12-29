# Permissions and limits

[Configuration](CONFIGURATION.md) · [Protocol](PROTOCOL.md) · [Server implementation](../src/MultiBotBridge.cpp)

The server treats addon input as untrusted. It exposes specific operations and checks their
arguments and permissions. There is no endpoint for executing arbitrary Playerbots command text.

## Who can do what?

| Operation | Access boundary |
| --- | --- |
| Read quest progress | Group members can see eligible bots' quests and counts across accounts. |
| Read outside the group | A one-time quest request must pass the bot's Playerbots security check. |
| Subscribe to progress | Requires a shared group, an eligible bot and server push enabled. SelfBots are excluded. |
| Receive gathering alerts | Requires player opt-in and a grouped bot under that player's direct control. |
| Automatic group reconnect | Requires current group membership and an allowed same-account or linked character, or a grouped AddClass bot. Guild membership alone never qualifies. |
| Connect or disconnect | The server checks the control relationship. An offline group slot alone is insufficient. |
| Raidus removal | Requires a managed Playerbot and normal uninvite rights. The group leader is protected. |

**Visibility is separate from control.** Turning off quest push cancels subscriptions while preserving
one-time reads. A party member can still read eligible bots' quest objectives. Payment objectives expose
the copper balance only up to the amount needed for the quest.

Update the addon as well as the Bridge. Older clients may send a manual `BOT_CONNECT` request
automatically. The server cannot distinguish it from a click. Manual guild access still follows
the Playerbots configuration.

## Quest progress limits

The server keeps two independent request histories keyed by requester character.
Each allows 48 requests in a rolling two-second window per character and tracks up to 512 characters.

- Single reads and `WATCH` share the first history. Authorization of the requested bot follows admission.
- A matching `UNWATCH` removes the requester's subscription before either budget is checked.
  The bot name and latest subscription token must match.
- Unmatched cancellations use the second history. An old token cannot cancel a newer subscription.

If all 512 entries in a history are active, a new requester can receive `RATE_LIMIT` even below
their own allowance. Back off and stagger refreshes across bots. A refused renewal leaves the existing
watch in place until it expires. Successful renewal resets its 180-second lifetime.

## State-changing actions

Checks vary by endpoint. The Bridge can recheck the session, map, group, bot security, physical item,
cooldown or plan at execution time. A roster entry or a previously successful read is insufficient.
Group orders use a limit of 40 matched bots. Bulk login and logout exclude the requester and use up to 39 targets.

When an action times out, refresh authoritative state before repeating it. Some operations reject replayed
tokens and some logins continue asynchronously. Never infer that a destructive action failed from silence alone.

## Diagnostics

Keep traffic logs disabled during normal operation unless needed. Restrict access to the server's log
directory and redact public bug reports. See [logging](CONFIGURATION.md#collect-diagnostics).
