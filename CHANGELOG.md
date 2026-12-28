# Selected changes

This history covers recent changes that affect server operators and addon authors.
See the [commit history](https://github.com/Wishmaster117/mod-multibot-bridge/commits/main/)
for individual fixes and the
[shared roadmap](https://github.com/Wishmaster117/MultiBot-Chatless/blob/main/docs/ROADMAP.md)
for ongoing work.

## Quest progress · [#38](https://github.com/Wishmaster117/mod-multibot-bridge/pull/38)

Compatible Questie-335 clients can read bot quest progress. Group members can see eligible bots'
quest objectives across accounts. Live updates require [explicit server configuration](docs/CONFIGURATION.md).
Matching cancellations work even when the request budgets are full.

## Build checks

The Linux, Windows and macOS workflows accept an optional `pr_number`.
Dispatch a workflow from `main` with an open PR number to build GitHub's test merge.
Leave the field empty to build the selected revision. The macOS workflow uses `macos-15`.

## Movement · [#71](https://github.com/Wishmaster117/mod-multibot-bridge/pull/71)

New orders stop superseded travel. The Bridge rejects unreachable flee orders.

## Vendor sales · [#70](https://github.com/Wishmaster117/mod-multibot-bridge/pull/70)

Stack sales preserve items needed for active quest objectives.

## Gathering alerts · [#54](https://github.com/Wishmaster117/mod-multibot-bridge/pull/54)

Controlled bots can report nearby mining and herbalism nodes. The server setting defaults to off.
Players can [opt in](docs/INTEGRATIONS.md#multibot-chatless-gathering-alerts) and choose sound or TomTom waypoints.
