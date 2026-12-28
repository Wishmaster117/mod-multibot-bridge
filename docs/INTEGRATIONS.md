# Client integrations

[Server settings](CONFIGURATION.md) · [Protocol examples](PROTOCOL.md) · [Permissions](SECURITY.md)

## Questie-335

Use a Questie-335 build that implements `QUEST_PROGRESS_V1`. The tracker can talk to the
Bridge directly without MultiBot Chatless. The server does not install or update the client addon.

| Mode | Server setting | Expected behaviour |
| --- | --- | --- |
| Periodic | `MultiBotBridge.QuestProgress.Push.Enable = 0` | Questie-335 requests a snapshot about every 60 seconds. |
| Live | `MultiBotBridge.QuestProgress.Push.Enable = 1` | The server sends a snapshot and subsequent changes. |

The refresh interval is a client choice. The server accepts individual reads in both modes.
Group members can see eligible bots' active quests and objective counts across accounts.
For payment objectives, the reported amount is the bot's copper balance capped at the required amount.

### Check live updates

1. Enable push, reload the server configuration and run `/reload` on the client.
2. Group with a non-SelfBot Playerbot that has an active quest with an unfinished objective.
3. Advance that objective on the bot. Check that the tracker updates before the next periodic refresh.
4. Leave the group and confirm that the subscription stops. A separate one-time read may still
   succeed if the player has independent access to that bot.

A client must renew a subscription within 180 seconds. Questie-335 normally renews every 60 seconds.
Receiving an update does not renew the subscription. If tracking stops after a few minutes,
check renewals and the [rate limits](SECURITY.md#quest-progress-limits).

## MultiBot Chatless gathering alerts

1. Enable `MultiBotBridge.GatheringAlerts.Enable` and reload the server configuration.
2. In [MultiBot Chatless](https://github.com/Wishmaster117/MultiBot-Chatless), open **Units → Gathering alerts**.
3. Select mining, herbalism or both. Choose sound and map waypoints separately.
4. Group with a bot you control and enable its non-combat **Gather** strategy.
   Approach a node the bot can see and gather while out of combat.

Personal bots, RandomBots and AddClass bots can qualify. Human players and SelfBots cannot.
The bot needs the appropriate profession, skill and, for mining, a suitable tool.
The alert identifies a nearby resource. It does not order the bot to move or collect it.

**TomTom is optional.** Without a compatible `TomTom.AddZWaypoint`, text and optional sound
still work. If only the waypoint is missing, check TomTom and whether the client can identify
the zone uniquely.

### Why alerts may be quiet

- Scans pause in combat. The server checks horizontal player-to-node range before rounding.
  A visible node can be above or below the player. An alert does not guarantee a walkable path.
- Each scan selects the nearest eligible unreported node. Multiple bots share one history
  of up to 256 node identifiers per player.
- Continuous eligible sightings keep duplicate alerts suppressed. After a gap, an expired
  report can be shown again. The default expiry is five minutes.
- Opting out stops scans. Toggling preferences preserves the scan deadline and unexpired reports.
  A group, map or instance change clears history. Logout discards server session state.

See the [client code](https://github.com/Wishmaster117/MultiBot-Chatless/blob/main/UI/MultiBotGatheringUI.lua)
and the [server configuration](CONFIGURATION.md) for range and timing.
