# Server configuration

[Installation](../README.md#installation) · [Client setup](INTEGRATIONS.md) · [Access rules](SECURITY.md)

Edit the active `MultiBotBridge.conf` in the module configuration directory used by your
`worldserver` installation. Keep the [distribution file](../conf/MultiBotBridge.conf.dist) as a reference.
When upgrading, merge new keys into your existing file. Use `0` for off and `1` for on.

## Settings

The values below come from the distribution file. Gathering distances use yards and timers use milliseconds.
The server clamps numeric gathering values to the ranges shown.

| Full key | Supplied value | Effect |
| --- | ---: | --- |
| `MultiBotBridge.EnableConsoleLogs` | 0 | Log startup and message traffic to the console. |
| `MultiBotBridge.EnableFileLogs` | 0 | Log startup, received and sent messages and rejections to disk. |
| `MultiBotBridge.EnableLootAdvice` | 0 | Compare eligible drops with equipped items for master loot advice. |
| `MultiBotBridge.QuestProgress.Push.Enable` | 0 | Allow live quest subscriptions for grouped bots. |
| `MultiBotBridge.GatheringAlerts.Enable` | 0 | Allow players to request herb and mining alerts. |
| `MultiBotBridge.GatheringAlerts.Range` | 60 | Horizontal player-to-node distance, 5–100 yards inclusive. |
| `MultiBotBridge.GatheringAlerts.IntervalMs` | 2000 | Delay between scans, 2,000–60,000 ms. |
| `MultiBotBridge.GatheringAlerts.ExpiryMs` | 300000 | Report lifetime, 60,000–3,600,000 ms. |

**Missing key** — The C++ fallback for `MultiBotBridge.EnableConsoleLogs` is `true`.
Keep the explicit `0` if you want quiet operation. File logging is independent of console logging.

## Example for a group server

Change these two existing settings to allow both live quest updates and gathering alerts.

```ini
MultiBotBridge.QuestProgress.Push.Enable = 1
MultiBotBridge.GatheringAlerts.Enable = 1
```

Reload the server configuration. Connected users can run `/reload` to renegotiate addon capabilities.
Players still choose their own gathering preferences. See [integration checks](INTEGRATIONS.md).

Disabling quest push cancels subscriptions. Clients can still fetch individual snapshots.
Disabling loot advice leaves manual loot assignment available.

## Collect diagnostics

1. Set `MultiBotBridge.EnableFileLogs = 1` and restart the server to capture startup.
2. Check `MultiBotBridge.log` under the worldserver's `LogsDir`. The Bridge keeps one active
   file and up to three rotations, with a 16 MiB threshold per file.
3. Reproduce the issue once. Record the time, the action and the Bridge, core, Playerbots and addon revisions.
4. Restore the previous logging settings. Redact character names and other identifying details before sharing logs.

If the log stays empty, check the active configuration path, directory permissions and startup warnings.
A file error can disable logging for the rest of the process. Fix the cause and restart before testing again.

[Configuration readers and logging implementation](../src/MultiBotBridge.cpp)
