# mod-multibot-bridge

Control Playerbots from [MultiBot Chatless](https://github.com/Wishmaster117/MultiBot-Chatless)
and track their quests in Questie-335 on a WoW 3.3.5a server.
The Bridge runs inside AzerothCore. It sends structured data to compatible addons
so they can update their interfaces without filling chat with automatic commands and replies.

[![Linux build][linux-badge]][linux-build]
[![Windows build][windows-badge]][windows-build]
[![macOS build][macos-badge]][macos-build]

[Install](#installation) · [Configure](#configuration) · [Troubleshoot](#troubleshooting) · [Docs](#documentation)

## Choose your client

| What you want | What to install on the client |
| --- | --- |
| Manage bots, equipment and group orders | [MultiBot Chatless](https://github.com/Wishmaster117/MultiBot-Chatless) |
| Track bot quest objectives | [Questie-335 setup](#questie-335) for WoW 3.3.5a. |
| Show gathering waypoints | MultiBot Chatless and a compatible TomTom. Text and sound work without TomTom. |

**Players** need a server with the Bridge installed. **Server administrators** can use one
installation for both client integrations.

## Questie-335

Use [Aldori15's Questie-335](https://github.com/Aldori15/Questie)
for WoW 3.3.5a (version `10.1.3-335` or later recommended).
Questie connects directly to the Bridge without requiring MultiBot Chatless.

1. Download the `335` branch and extract the `Questie-335` folder into `Interface/AddOns/`.
2. Enable Questie from the AddOns menu, log in and group with a Playerbot.
   Hover over a quest target to see the bot's progress in the tooltip.
3. For map and minimap icons, open **Questie Options → General** and enable
   **Show party members' tracked quest objectives**.

Questie checks progress about every 60 seconds by default. Server admins can enable
[live updates](docs/INTEGRATIONS.md#questie-335).

## Features

| Area | What you can do with MultiBot Chatless |
| --- | --- |
| Roster | Check presence, connect and disconnect bots, manage groups and add bots by class. |
| Combat | Change strategies, choose formations and issue follow, stay, attack and flee orders. |
| Equipment | Inspect bags, manage outfits, trade, sell, deposit items and plan automatic gearing. |
| Quests | Accept quests, interact with NPCs and objects, choose rewards and abandon quests. |
| Professions | Craft recipes, enchant trade items and receive nearby mining or herb alerts. |
| Characters | Inspect talents, spells and reputation, manage hunter pets and warlock stones. |

See the [feature guide](docs/FEATURES.md) for restrictions and examples.
Manual Playerbots commands and some native feedback still use chat.

## Installation

1. Start with a working [AzerothCore Playerbot][core] server and the current official
   [mod-playerbots][bots] `master`. The supported core branch is `Playerbot`.
   Check that bots work before adding the Bridge.
2. From the root of your AzerothCore source tree, run this command.

   ```bash
   git clone https://github.com/Wishmaster117/mod-multibot-bridge.git modules/mod-multibot-bridge
   ```

3. Run CMake configuration and generation again. Rebuild and install `worldserver`
   using your usual AzerothCore build procedure.
4. In the running server's module configuration directory, create `MultiBotBridge.conf`
   from the [supplied template](conf/MultiBotBridge.conf.dist) if needed.
   Preserve existing settings when upgrading.
5. Start the rebuilt server, enable your client addon and log in. To verify startup in the console,
   temporarily set `MultiBotBridge.EnableConsoleLogs = 1` before starting the server.
   Look for `mod-multibot-bridge loaded`, then restore your preferred logging setting.

**Upgrading** — Check the core and Playerbots branches together, rebuild the Bridge
with them and compare your active configuration with the updated template.

## Configuration

These optional features are off in the supplied configuration. Set the relevant key to `1`
in `MultiBotBridge.conf` and reload the server configuration.

| Setting | Effect |
| --- | --- |
| `MultiBotBridge.QuestProgress.Push.Enable` | Send live changes to subscribed quest trackers. |
| `MultiBotBridge.GatheringAlerts.Enable` | Allow players to opt in under **Units → Gathering alerts**. |
| `MultiBotBridge.EnableLootAdvice` | Offer master loot recommendations for controlled bots. |

**Quest visibility** — Group members can read eligible bots' quest logs and objective counts,
including bots controlled by another account. This grants no control over those bots.
Turning off live updates leaves this read access in place.

## Troubleshooting

| Symptom | First check |
| --- | --- |
| No startup message | Console logs are off in the template. Enable them and check the rebuilt executable. |
| Bridge unavailable in the UI | Check the addon version and CMake module list, then reconnect. |
| Quest updates arrive periodically | Check [client and server requirements](docs/INTEGRATIONS.md#questie-335). |
| No gathering alerts | Check server settings, preferences and [bot requirements](docs/INTEGRATIONS.md). |

For diagnostics, see [logging and configuration](docs/CONFIGURATION.md).

## Documentation

- [Features](docs/FEATURES.md) — bot management, group orders and character actions
- [Configuration](docs/CONFIGURATION.md) — all settings, limits and logging
- [Integrations](docs/INTEGRATIONS.md) — Questie-335, gathering alerts and TomTom
- [Protocol](docs/PROTOCOL.md) — MBOT messages, capabilities and examples
- [Security](docs/SECURITY.md) — access rules, rate limits and data visibility
- [Change history](CHANGELOG.md) · [Shared project roadmap][roadmap]

## Credits

Built on [AzerothCore Playerbot][core] and [mod-playerbots][bots].
Thanks to [Aldori15](https://github.com/Aldori15) for quest tracking,
[Daxaar](https://github.com/Daxaar) for gathering alerts and
[Jellypowered](https://github.com/Jellypowered) for earlier Bridge contributions.
The [project roadmap][roadmap] records the historical attributions.

[core]: https://github.com/mod-playerbots/azerothcore-wotlk/tree/Playerbot
[bots]: https://github.com/mod-playerbots/mod-playerbots/tree/master
[roadmap]: https://github.com/Wishmaster117/MultiBot-Chatless/blob/main/docs/ROADMAP.md
[linux-build]: https://github.com/Wishmaster117/mod-multibot-bridge/actions/workflows/linux-build.yml
[linux-badge]: https://github.com/Wishmaster117/mod-multibot-bridge/actions/workflows/linux-build.yml/badge.svg?branch=main
[windows-build]: https://github.com/Wishmaster117/mod-multibot-bridge/actions/workflows/windows-build.yml
[windows-badge]: https://github.com/Wishmaster117/mod-multibot-bridge/actions/workflows/windows-build.yml/badge.svg?branch=main
[macos-build]: https://github.com/Wishmaster117/mod-multibot-bridge/actions/workflows/macos-build.yml
[macos-badge]: https://github.com/Wishmaster117/mod-multibot-bridge/actions/workflows/macos-build.yml/badge.svg?branch=main
