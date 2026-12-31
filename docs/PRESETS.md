# Presets

Three configs for a node that people run for each other: **Friends**, **Friends, for a while** and **Help the
network**. Each is a whole config file (`config_version` 1, [CONFIGURATION.md](CONFIGURATION.md)) that holds only the
preset's own settings. A parent, such as an app that starts the node, picks one and starts `pp-node-plus` with it
(`--config <file>` or `PP_CONFIG`; under `--child`, [CHILD.md](CHILD.md)). The presets turn the relay role on, so they
need `pp-node-plus`: `pp-node` refuses to start with them.

**Where they are:** `packaging/pp-node/presets/` in this repository (`friends.json`, `friends-for-a-while.json`,
`help-the-network.json`). The pp-node-plus release archive carries them in `presets/` beside the binary, so a parent
reads the presets of the release it runs and keeps no copy of its own.

## What each one sets

| Setting | Friends | Friends, for a while | Help the network |
|---|---|---|---|
| Relay, mailbox, store (`node.relay`, `.mailbox`, `.store` `.enabled`) | on | on | on |
| Listed in the directory (`node.listed`) | off | off | on |
| DHT taking part (`mesh.capabilities.dht`) | off (it must be, while not listed) | off | on |
| DHT help for others (`node.dht.help`) | off | off | on, the strangers' pool at its defaults |
| Circuit relay (`mesh.capabilities.circuit_relay`) | off | off | on |
| Media relay (`mesh.capabilities.media_relay`) | on | on | on |
| Media relay for strangers (`mesh.media_relay_strangers`) | `never` | `never` | `always` |
| Media relay pricing (`mesh.pricing.media_relay`) | volunteer, 0 | volunteer, 0 | volunteer, 0 |
| Per member (`node.store.quota_bytes`) | 256 MiB | 256 MiB | 256 MiB |
| Reads per member a day (`node.store.read_bytes_per_day`) | 4 GiB | 4 GiB | 4 GiB |
| Public files (`node.store.anyone_by`) | nobody | nobody | nobody |
| Grace after a member stops (`node.relay.grace_days`) | 30 days | 1 day | 30 days |

Everything else is the node's default ([CONFIGURATION.md](CONFIGURATION.md)). The helpers are the build's default
ones: no preset names `node.helpers`. The mailbox's 1 GiB, all together, is the node's own bound, so no preset sets
`node.mailbox.max_total_bytes`.

## Whom each service serves

Who may register is the relay's fixed rule, not a preset's: the owner, an invitee, or an account a receipt admits.
Paying lets nobody in.

**Friends** serves the owner and the accounts the owner lets in, and nobody else:

- **Relay, mailbox and store:** the accounts registered with the relay: the owner, and those the owner lets in (an
  invite, or a receipt the owner or the relay signed).
- **Media relay:** the devices on those accounts' cards. A stranger's quote is refused.
- **Circuit relay:** nobody. A stranger's bridge is refused.
- **DHT:** none. The node takes no part and helps nobody walk. It finds others through its helpers.
- **Directory:** the node is not listed. The people it serves find it from their link or card.

**Friends, for a while** serves the same people in the same way. Only the grace is shorter: a member who stops (its
registration ends, or the owner revokes it without deleting) can take out what the relay keeps for it for one day,
not thirty. The day is there so that a renewal that comes late, from a phone that was off for a night, does not lose
a member's mail and files. A grace of 0 is valid too (`node.relay.grace_days`, 0–365): what a member kept then goes
as soon as it stops.

**Help the network** serves the same people, and others too:

- **Relay, mailbox and store:** as Friends. They are never served to strangers.
- **Media relay:** the members' devices, and any other device too, at the volunteer rate (free).
- **Circuit relay:** any device that parks on the node, within the node's capacity.
- **DHT:** the node takes part and keeps records for others. It walks the DHT for askers that ask it to: the members'
  devices within the helper's limits, and any other asker within the strangers' pool
  ([CONFIGURATION.md](CONFIGURATION.md), `node.dht.help_limits`).
- **Directory:** the node is listed, as any listed node is (its row, its DHT record).

## What a preset leaves to its parent

A preset names no folder, port or secret. The parent gives these by the environment over the file, without editing it
([CONFIGURATION.md](CONFIGURATION.md)):

| What | Variable |
|---|---|
| The data folder | `PP_NODE_DATA_DIR` |
| The node's UDP port | `PP_NODE_AMP_UDP_PORT` |
| The status address and its token | `PP_NODE_STATUS_ADDR`, `PP_NODE_STATUS_TOKEN` |
| The PIN | `PP_NODE_PIN_FILE` or `PP_PIN` |
| The space for members' files, all together | `PP_NODE_STORE_MAX_TOTAL_BYTES` |

The space for members is the parent's to choose, since it knows the disk. When the parent sets none, the node's own
bounds hold: 2 GiB for the store, 1 GiB for the mailbox, and 1 GiB of free disk the store never uses. No preset runs
without a bound.

A preset is read at start. To change it, the parent stops the node and starts it again with another file. The
members, their mail and their files stay: they are in the data folder, not the preset.

## Tests

- `pp_node_presets_test`: each file loads with the node's loader, says what the table above says, passes the start's
  rules (not listed means no DHT; helping follows taking part), and keeps the node's own bounds. Each file holds only
  keys the node reads, so a mistyped key fails the test. At start such a key would only be logged and ignored.
- The node lab ([tools/lab/README.md](../tools/lab/README.md)) runs the real `pp-node-plus` on each file, P1 to P3.
