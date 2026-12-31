# Configuring pp-node

<!-- Moved here with pp-node, 2026-11-28; earlier history is in the repository pp-node came from. -->

## `pp-node` deploy overlays

**`pp-node`** reads the config file schema it shares with the app (`mesh`, `backend`, `registration`, `capabilities`, …); this page is the node's own part (the shared `mesh.*` keys, `mesh.capacity` and the rest, are documented with the app's configuration). It applies deploy env, then CLI, over the file:

**CLI flags → environment → config file → defaults**

Run by a parent process (`--child`): [CHILD.md](CHILD.md), its life on its standard input and its claim code on its
standard output.
Three ready configs for a node people run for each other (Friends, Friends for a while, Help the network):
[PRESETS.md](PRESETS.md).

| Variable | Maps to | Notes |
|----------|---------|--------|
| `PP_PIN` | profile unlock | Required (or `--pin`). Secret — never bake into images. Was `PP_BROWSER_PIN`: still read, with a warning, for one release |
| `PP_NODE_PIN_FILE` | the kept PIN file | Read when neither `--pin` nor `PP_PIN` is given. Unset: `<data dir>/pp-node-pin`. The file must be its owner's alone (mode 0600); one others can read, or an empty one, stops the start. The first-run page writes it (projects/home-node HN004); an operator who sets `PP_PIN` never needs it |
| `PP_CONFIG` | config file path | Or `--config` (was `PP_BROWSER_CONFIG`: still read, with a warning, for one release). Without either, pp-node runs on defaults and these overlays — it never reads the desktop app's config file of the same user |
| `PP_NODE_DATA_DIR` | `data_dir` | Volume mount path. Unset (and no `data_dir`): a `pp-node` folder beside the app's default data root, never the app's own |
| `PP_NODE_AMP_UDP_PORT` | `mesh.amp_udp_port` | Org seed should pin **443** to match default ADP bootstrap. A set port is the node's for good: when its socket dies and is reopened, it comes back on that port, or the reopen fails (another program holds it) and is tried again; the node never moves to another port. Unset or 0: a port the system picks, which such a reopen may trade for another when it is taken; the node's listen address and its status name the new port at once, the addresses it found itself (a router mapping, a dial-back) once they are checked again, and its directory listing at its next check. Addresses set in `mesh.advertise_multiaddrs` do not move: a node that sets them should set this port too. A value over 65535 in the config file stops the start, and so does a `PP_NODE_AMP_UDP_PORT` that is not a whole number from 0 to 65535 (an empty one is unset; spaces alone are not a port) |
| `PP_NODE_HELPERS` | `node.helpers` | The public nodes this node may use (projects/home-node HN009): to look others up, to have its reach checked from outside, and to park on when it can't be dialled. Comma-separated **ADP** multiaddrs with `/p2p/` (`/udp/…/adp/2/p2p/…`). A helper is dialled at its own address, so only a usable direct address is one: an entry that is not (a relayed `/p2p-circuit/` address, one without `/p2p/`, the versionless `/adp/1.0.0/` form, another wire version, a mistyped host or port) is not used, and the start logs a WARNING naming it and why. When no entry is usable, the node runs with no helpers, not the default ones, and logs it at ERROR: name a relay the node parks on by the relay's own address, give `none` for no helpers, or leave it unset for the default ones. `none` (or `[]` in the file): no helpers. Not set: the build's default list (a production build: the organisation's seeds). They are the mesh's configured seeds, its hop policy and its query peers: no other node is asked for lookups, checks reach, or is parked on. With no helpers nothing is parked, probed or looked up in the background, and the node is reachable only at its own address (or its router's mapping) |
| `PP_NODE_LISTED` | `node.listed` | Whether the node is in the directory (HN009): its row at start, when its addresses or relays change and every 12 hours, its heartbeat where `mesh.mesh_heartbeat` is on, a DHT record where `capabilities.dht` is on. Same bool forms. Not set: listed when `mesh.advertise_multiaddrs` is set. Not listed: no row, no heartbeat; the people it serves find it from their link or card (it is not announced, but not secret: whoever can read the card of someone it serves can read its address there). Set off with `capabilities.dht` set on: the start is refused (its DHT record would list it), naming both |
| `PP_NODE_BOOTSTRAP_PEERS` | `mesh.bootstrap_peers` | **The old name of the helpers**, read when `node.helpers` / `PP_NODE_HELPERS` are not set (an empty list keeps the default, as before). With both set the new name is used, and the start logs a WARNING naming both |
| `PP_NODE_CAP_CIRCUIT_RELAY` | `capabilities.circuit_relay` | `true`/`1`/`yes`/`on` or `false`/`0`/`no`/`off` |
| `PP_NODE_CAP_MEDIA_RELAY` | `capabilities.media_relay` | Same bool forms |
| `PP_NODE_MEDIA_RELAY_STRANGERS` | `mesh.media_relay_strangers` | `never` or `always`. Whom the media relay serves beyond the relay's members; see **Who the media relay serves** below. Not set: `always`. Any other value refuses the start |
| `PP_NODE_CAP_DHT` | `capabilities.dht` | Same bool forms (Node DHT participation; default off) |
| `PP_NODE_DHT_K` | `dht.k_bucket_size` | 1–20 (default 20). Labs only: a small k makes lookups walk |
| `PP_NODE_DHT_HELP` | `node.dht.help` | Same bool forms. Walk the DHT for askers that ask it to (pp-cpp-mesh docs/DHT.md § 8.2), within the limits below. Not set: as `capabilities.dht` (a node that takes part helps); a node that does not take part never helps. Askers the node knows use the whole of the limits; any other asker shares the strangers' pool. The known askers are the devices on the cards of the accounts registered at its relay, not revoked: the owner, and those the owner let in (its invite, or a receipt the owner or the relay signed); a node without the relay role knows none. A card lists at most 5 devices, so one member holds at most 5 × `asker_in_flight` walks in flight and 5 × `asker_per_minute` a minute (5 of 8 and 30 of 120 at the starting values). The owner who finds one member taking too much revokes its invite: its devices are strangers again within a minute. `/status` → `dht_stats.help` shows the counts while it helps |
| `PP_NODE_DHT_HELP_IN_FLIGHT` / `_PER_MINUTE` | `node.dht.help_limits.in_flight` / `.per_minute` | The helper's walks in flight, and walks begun in a minute: a count of at least 1 (to stop helping, set `node.dht.help` false). Not set: the mesh's starting values (8, 120) |
| `PP_NODE_DHT_HELP_STRANGERS_IN_FLIGHT` / `_STRANGERS_PER_MINUTE` | `node.dht.help_limits.strangers_in_flight` / `.strangers_per_minute` | The strangers' pool, within the helper's limits: 0 serves known askers only. Not set: 6, 90, lowered to fit under the helper's |
| `PP_NODE_DHT_HELP_NETWORK_IN_FLIGHT` | `node.dht.help_limits.network_in_flight` | Strangers from one network (an IPv4 /24 or IPv6 /48) in flight, within the strangers' pool. Not set: 3, lowered to fit |
| `PP_NODE_DHT_HELP_ASKER_IN_FLIGHT` / `_ASKER_PER_MINUTE` | `node.dht.help_limits.asker_in_flight` / `.asker_per_minute` | One asker's, within the helper's: at least 1. Not set: 1, 6. A limit that is set out of this order, or not a count, refuses the start, naming it |
| `PP_NODE_CAPACITY_RESERVATIONS` / `_BRIDGES` / `_GROUP_CALLS` | `mesh.capacity.*` | A positive count; anything else keeps the config's |
| `PP_NODE_LIMITS_MAX_LINKS` / `_MAX_PENDING_INBOUND` | `mesh.limits.max_links` / `.max_pending_inbound` | The link table (links; inbound handshakes pending at once): a positive count. Unset: the serving node's preset (16384 / 128) |
| `PP_NODE_LIMITS_PER_SOURCE` / `_MAX_SOURCES` / `_PER_ASSOCIATION` / `_OPENS` | `mesh.limits.per_source` / `.max_sources` / `.per_association` / `.opens` | Amp's budgets: datagrams naming no association per source a second, sources counted a window, plain datagrams per association before keys, channel opens per peer a second. A count, `0` turns that budget off. Unset: the serving node's preset (256 / 16384 / 256 / 2048) |
| `PP_NODE_LIMITS_MIN_REKEY_INTERVAL_MS` / `_TURN_BUDGET_US` | `mesh.limits.min_rekey_interval_ms` / `.turn_budget_us` | A peer's rekeys answered at most this often (ms); the io lane's turn budget (µs). `0`: off. Unset: the preset (10000 ms / 10000 µs) |
| `PP_NODE_LIMITS_UNANSWERED_SEND_WINDOW_MS` | `mesh.limits.unanswered_send_window_ms` | How long a link's sends may go unanswered (ms) before Amp probes it; a probe unanswered for 2 s more drops the link, and with it the seat or reservation it carried. Unset: the preset, 15000 ms for every role, devices too. **Both ends of a link must be as patient:** an end that let go discards the other's later packets without a word, so a device keeps sending into nothing. Lowering it on a relay drops a slow device's seat sooner (one whose own network goes quiet for longer than the window loses its seat and redials); raising it keeps a vanished device's seat longer. `0`: off (a vanished peer is then let go after the link's keepalive window, about 50 s for a hot link) |
| `PP_NODE_CAPACITY_LINKS` | `mesh.limits.max_links` | **Deprecated** (the link table was `mesh.capacity.links` before pp-cpp-core v4): read as `PP_NODE_LIMITS_MAX_LINKS`, with a warning, unless that is set (then ignored, warned). A file's old `mesh.capacity.links` is read the same way by the config loader |
| `PP_NODE_LAB_DHT_FIND` | — | `1`: status HTTP serves `GET /dht/find?peer_id=…` (starts a lookup). Labs only — leave unset on a reachable status port |
| `PP_NODE_CAP_LEDGER_GATEWAY` | `capabilities.ledger_gateway` | Same bool forms (default off; no chain runtime yet) |
| `PP_NODE_ADVERTISE_MULTIADDRS` | `mesh.advertise_multiaddrs` | Comma-separated **public** multiaddrs for directory publish (never `0.0.0.0`). The node's directory row and its DHT records list the same addresses: these first, then the addresses the node has verified (a public listen address, a router mapping, a dial-back that proves reach), private ones dropped beside a public one. Behind a NAT the address the seed sees is never published on its own (pp-cpp-mesh HR008): a hand-made port forward reads `forward_unverified` until its outside address is set here; a wildcard bind is never published. Both are read afresh (the row at each request, the records at each publish) |
| `PP_NODE_MESH_PUBLISH` | `mesh.mesh_publish` | **The old name of listed**, read when `node.listed` / `PP_NODE_LISTED` are not set (both set: the new one, with a WARNING). Register/renew as `entity_kind=mesh_node` in the registration relay's directory. Default on when the advertise list is non-empty. The row lists `mesh.advertise_multiaddrs`, else the public addresses the node has verified (a router mapping, a dial-back that proves reach), and the relays it is parked on while reachable only through them (`relays`; `[]` when none, so the directory drops old ones). A node listed by its relays alone claims no capability. A changed listing is published again, at most once a minute; with neither an address nor a relay nothing is published |
| `PP_NODE_MESH_HEARTBEAT` | `mesh.mesh_heartbeat` | Signed liveness heartbeat to the directory every 5 min (needs mesh publish). Default **off**: opt-in for org seeds (it tells the directory when the node is up and from where) |
| `PP_NODE_REGISTRATION_BASE_URL` | `registration.base_url` | Mesh directory register/renew HTTP base (e.g. `https://backend.example.test/api/relay`); setting it clears `registration.relay_id` (that was another relay's) |
| `PP_NODE_REGISTRATION_RELAY_ID` | `registration.relay_id` | The relay id that relay proves, `relay:…` ([pp-node relay identity](#pp-node-relay-identity)); default the compiled `PP_RELAY_ID_PROD` with the compiled registration URL. Required for any other registration URL outside developer builds; the build's placeholder `pending` and a value not of the form are refused in every build |
| `PP_NODE_RELAY_CONTENT_SHA256` | `relay.content_sha256` | Same bool forms; send `x-amz-content-sha256` on relay POST/PUT (default off) |
| `PP_NODE_IDENTITY_SEED` | deterministic identity | ≥32-byte hex master seed; HKDF `pp-node-identity-v1` → device ML-DSA + account ML-DSA + account ML-KEM. Empty volume mints stably; existing `identity.enc` **fail-closed** on mismatch |
| `PP_NODE_PROFILE` | profile label | Or `--profile`. The node profile with that label, else a new one; a profile of the old layout keeps its old id as its label |
| `PP_NODE_STATUS_ADDR` | status HTTP bind | Default `127.0.0.1:18518`; empty disables. Set `0.0.0.0:18518` (or a host IP) to expose for console/probes — ADDR alone is enough |
| `PP_NODE_STATUS_TOKEN` | status Bearer token | Optional; when set, required for `/healthz`, `/status` and `/metrics` |
| `PP_NODE_FIRST_RUN` | first-run mode | Or `--first-run`. With no PIN from `--pin`, `PP_PIN` or the kept PIN file, the start waits while the status server's home page (`/`) asks for one: twice for a new node, once for a node whose kept PIN was lost. The page keeps it (`PP_NODE_PIN_FILE`) and the start goes on. The page answers only clients on private addresses, for a Host that is an address, a one-label name, `.local`, `.lan` or `.home.arpa`, and takes only its own form (projects/home-node HN003). Without a status token, every route of the status server then answers home clients only. In a container whose only addresses are container-network ones, the page and the log say to give it the host's network. Off: no PIN fails the start, as a server wants. Needs a status bind; a home network needs `PP_NODE_STATUS_ADDR=0.0.0.0:18518`. The Debian unit and the home compose file turn it on; the image does not |
| `PP_NODE_RESET` | the reset | Any value resets once (projects/home-node HN003): at that start the node moves its data and kept PIN aside into `<data dir>/reset-<UTC time>/` (kept, not deleted) and starts as a new node. The value applied is recorded, so a setting left on doesn't reset every restart; unset it, and a later value resets again. For a container screen; from a shell, `pp-node operator reset` with the node stopped |
| `PP_NODE_RESET_FILE` | the reset file | A file there asks for the same reset at the next start, and is removed (the Pi image: its boot partition). Unset: `<data dir>/pp-node-reset` |
| `PP_NODE_LOG_LEVEL` | log level | Or `--log-level`: `debug` \| `info` (default) \| `warning` \| `error`; `--debug` = `debug`. A server's log: unlike the desktop app's quiet default, startup, listen address, ledger role and shutdown show at `info` |
| `PP_NODE_LEDGER_ROLE` | ledger role | Or `--ledger-role`: run a pp-ledger `relay` or `miner` on this node's mesh (one per node; a beacon runs standalone only). Unset: none |
| `PP_NODE_RELAY_ENABLED` | `node.relay.enabled` | Same bool forms. The relay role of a build that has it (pp-node-plus): with it on, the node is a relay; default **off**. On in a build without it, the node refuses to start ([Node services](#pp-node-services-node)) |
| `PP_NODE_RELAY_CERTIFICATE` | `node.relay.certificate` | The file holding the relay's certificate ([Node services](#pp-node-services-node)) |
| `PP_NODE_MAILBOX_ENABLED` | `node.mailbox.enabled` | Same bool forms. The mailbox, a service the relay serves; default **on**, but it runs only while the relay role does |
| `PP_NODE_MAILBOX_RETENTION_DAYS` / `_MAX_RECORDS` / `_MAX_BYTES` / `_MAX_TOTAL_BYTES` | `node.mailbox.*` | Whole numbers within their bounds ([Node services](#pp-node-services-node)); anything else fails the start, naming the key |
| `PP_NODE_STORE_ENABLED` | `node.store.enabled` | Same bool forms. The store, a service the relay serves; default **on**, but it runs only while the relay role does |
| `PP_NODE_STORE_<KEY>` | `node.store.<key>` | Each store setting by its key in capitals (`PP_NODE_STORE_QUOTA_BYTES`, `PP_NODE_STORE_ANYONE_BY`, …), within its bounds ([Node services](#pp-node-services-node)) |
| `PP_NODE_LEDGER_DIR` | ledger work directory | Or `--ledger-dir`; default `<profile data dir>/ledger`. pp-ledger's own `config.json`, keys and data — its schema, not this file's ([pp-ledger PLATFORM_INTEGRATION.md](https://github.com/people-post/pp-ledger/blob/main/docs/architecture/PLATFORM_INTEGRATION.md)) |

**Mesh heartbeat (opt-in):** with `mesh_publish` **and** `mesh_heartbeat` on (`PP_NODE_MESH_HEARTBEAT=1`; off by default — it tells the directory when this node is up and from which address, so it is meant for org-run seeds) and `registration.base_url` set, pp-node signs and posts a liveness heartbeat every 5 minutes, re-registers when the directory forgot it, and reports `retiring` on SIGTERM/SIGINT (fixed interval). A failed first registration is retried with backoff (10 s doubling to 5 min). On a **loopback** status bind, `POST /control/state` moves the reported state (same Bearer token when set; other binds answer 405; JSON `Content-Type` required, requests with an `Origin` header or a non-loopback `Host` get 403):

```
curl -sS -X POST -H 'Content-Type: application/json' -d '{"state":"draining"}' http://127.0.0.1:18518/control/state
```

States only advance `active` → `draining` → `retiring`; `draining` → `active` is allowed, `retiring` is final (409).


## Who the node talks to (`pp-node operator status`)

The node says what its two settings decide and who it talked to in the last 24 hours (projects/home-node HN010): on
its home page, in `/status`, and from a shell with `pp-node operator status` (any build, with the node running: it
reads the status server at `--status-addr` / `PP_NODE_STATUS_ADDR`, with `PP_NODE_STATUS_TOKEN` when one is set;
`--json` prints the whole status). `/status` adds:

- `helpers`: `{source: "default" | "set" | "none", nodes: [...]}`; `listed`: `{value, source: "default" | "set"}`.
- `kind`: the page's line for what the node does on its own, built from the parties it opens.
- `parties`: one row per party, `kind` (`helper`, `directory`, `router`, `payment_network`, `ledger`, `accounts`,
  `caller`, `peer`), `who`, `for`, `opened_by` (`node`, `them`, `both`), `count_today` (links and channels in the last
  24 hours, where counted), `last_ms`, and `note` (the page's words). A party the mesh saw adds `links` (`by_node`,
  `by_them`), `asked` (what this node asked of it) and `opened` (what it opened here), each by purpose (`lookup`,
  `directory`, `reach_probe`, `punch`, `relay`, `media_relay`, or a product's protocol id) → channels: a node that
  dials this one for a reach check every minute reads `opened: {"reach_probe": …}`. `operator status` prints them
  under each row. Each helper is a row, contacted or not; the apps
  of the people it serves are one row, a count; callers (peers that opened links here more than once) and peers the
  node dialled are the ten most frequent, `parties_more` the rest.
- `reach.router`: the router's port held open for the node, and whether an outsider has come in through it yet; a
  node with no helper and no configured address that nobody reached from outside says `reach.answer: "not_known"`.

## pp-node services (`node`)

The settings of a node's optional services, one section each (`node.<service>`; projects/node-relay NR001, node-services SV007): the relay role (`relay`) and each service a relay serves (`mailbox`, `store`). They are the same whichever build has the service. A build without the service ignores its section, with one log line, unless the section asks for it (`enabled: true`, or `PP_NODE_<SERVICE>_ENABLED`): then the node refuses to start, so an operator never believes a service runs that does not.

```json
{ "node": { "relay": { "enabled": true },
            "mailbox": { "retention_days": 7, "max_records": 1000, "max_bytes": 16777216,
                         "max_total_bytes": 1073741824 },
            "store": { "quota_bytes": 268435456, "max_total_bytes": 2147483648 } } }
```

| Key | Default | Bounds | What |
|-----|---------|--------|------|
| `node.relay.enabled` | `false` | | The relay role (pp-node-plus): with it on, the node is a relay that accounts register with. Off until enabled: a node never serves accounts unasked (NR007) |
| `node.relay.certificate` | `<profile dir>/relay/relay.cert` when present | a file | The relay's certificate: version 2 with the Amp binding (pp-specs [`contracts/relay/CERTIFICATE_V2.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/CERTIFICATE_V2.md)), standard base64, made by the relay's operator set for this node's key. Checked at start: one that does not read, certifies another node's key or lacks the Amp binding fails the start, saying why. None: the relay answers `relay_identity` with `relay_identity_unavailable`, so clients cannot pin it yet, and it can be claimed: `claim_request` and `claim` (pp-specs [`contracts/relay/CLAIM.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/CLAIM.md)) install the certificate the claiming app made, with the claim code the home page shows |
| `node.relay.payment_network` | none | a network id | A ledger network the relay reads payments on; with the next two it stands for a network card (all three or none), over the folder's card for that network |
| `node.relay.payment_ledger` | none | a multiaddr with `/p2p/` | A node of that network to read from |
| `node.relay.payment_genesis` | none | 64 hex digits | That network's genesis hash |
| `node.relay.payment_networks` | `<profile dir>/networks` | a folder | Network cards (`*.json`, one each) for the ledger networks the relay can read; two cards for one network that disagree on its genesis are both refused, and the start log names what was not read |
| `node.relay.payment_quote_hours` | 24 | 1–168 | How long a quote for payment lasts |
| `node.relay.grace_days` | 30 | 0–365 | The grace after an account stops (its registration ends, or the owner revokes its invite without deleting): it can still take out what the relay keeps for it. Also the shortest end notice the owner may give (`end-set`). Reported to anyone as `limits.grace_s` in `offers` |
| `node.mailbox.enabled` | `true` | | The mailbox, a service the relay serves; it runs only while `node.relay.enabled` is on |
| `node.mailbox.retention_days` | 7 | 1–30 | How long a record waits at most; a sender's `ttl_s`, or an urgent record (2 min), sooner |
| `node.mailbox.max_records` | 1000 | 1–1,000,000 | Records waiting per account, read or not; past it the account's oldest read records make room, and when they cannot the mailbox takes nothing new for that account (`busy`) |
| `node.mailbox.max_bytes` | 16 MiB | 256 KiB–64 GiB | Bytes waiting per account (the sealed records), the same way |
| `node.mailbox.max_total_bytes` | 1 GiB | 1 MiB–1 TiB | Bytes waiting in every mailbox together: the node's budget; past it the recipient's oldest read records make room, and when they cannot the mailbox takes nothing new (`busy`) |
| `node.store.enabled` | `true` | | The store, a service the relay serves (projects/store): friends' apps keep files here, opaque to the node; it runs only while `node.relay.enabled` is on |
| `node.store.quota_bytes` | 256 MiB | 1 MiB–1 PiB | All of one account's holds, pending ones included; each holder is charged a blob's full length |
| `node.store.owner_quota_bytes` | 0 | 0–1 PiB | The owner's quota; 0: the node's budget |
| `node.store.max_blob_bytes` | 0 | 0–1 PiB | One blob; 0: the account's quota |
| `node.store.max_total_bytes` | 2 GiB | 16 MiB–1 PiB | All blobs together, each counted once: the node's budget; past it the store takes nothing new (`store_full`) |
| `node.store.disk_reserve_bytes` | 1 GiB | 0–1 TiB | Free disk the store never uses |
| `node.store.max_hold_days` | 0 | 0–36500 | The longest hold; 0: no limit, and only then may a hold last until released |
| `node.store.max_pending` | 4 | 1–100 | Holds per account still being uploaded |
| `node.store.pending_hours` | 24 | 1–168 | How long an upload may go without a piece landing before its hold ends |
| `node.store.read_bytes_per_day` | 4 GiB | 0–1 PiB | What one account may read in a day (UTC); 0: no limit. The owner has none |
| `node.store.anyone_by` | `nobody` | `nobody`, `owner`, `accounts` | Who may keep a file anyone can read (a public link); reports of such files reach the operator |
| `node.store.public_read_bytes_per_day` | 2 GiB | 0–1 PiB | What readers without an account may read in a day, all together |
| `node.store.public_peer_read_bytes_per_day` | 256 MiB | 0–1 PiB | What one such reader (one PeerId) may read in a day |
| `node.store.scrub_days` | 30 | 1–365 | Every blob is read back and checked within this many days; a damaged piece is asked again of a holder's app |
| `node.store.scrub_bytes_per_s` | 8 MiB | 64 KiB–1 GiB | How fast that reading goes |

A value of the wrong type or out of bounds fails the start, naming the key; a key a section does not know is logged and ignored. The mailbox's store is `<profile dir>/mailbox/mailbox.db`; the store's is `<profile dir>/store` (`store.db` and
`blobs/`). `offers` reports to anyone what the relay enforces of both (`limits`), and an owner's offer that promises
more is refused.

What is past its time (mail, registrations, challenges) is deleted every 10 minutes and at each start. A sender may
send 120 records a minute (and one not registered here 120 a minute from one Amp peer), as the HTTPS relay allows.
`/metrics` adds `pp_relay_calls_total{op,outcome}`, `pp_relay_registrations`, `pp_mailbox_records`,
`pp_mailbox_bytes`, `pp_mailbox_accounts` and `pp_mailbox_watches`; a relay with an owner adds
`pp_relay_offer_price_minor`, `pp_relay_pay_quotes{state}`, `pp_relay_pay_open_accounts` and
`pp_relay_pay_network_available{network}`. The store adds `pp_store_*` ([METRICS.md](METRICS.md)).

### The store (`pp-node operator store`)

The store keeps friends' files as opaque blobs (pp-specs [`contracts/relay/STORE.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/STORE.md);
projects/store). It moves bytes only on direct or punched links, never through a public node; a node reached only
through public nodes still serves friends whose phones get punched to it, and its status page says so. The owner's
status page has a "Store" line: on, off or full, bytes of the budget, the largest share one account keeps (no names),
damaged pieces waiting for a friend's app, and reports waiting.

With the node stopped (as for the commands below), a pp-node-plus reads and acts on its store:

```bash
pp-node-plus operator store                                 # blobs by state, bytes, holds, reports waiting
pp-node-plus operator store accounts [--account account:…]  # each account's holds and bytes; one account's holds
pp-node-plus operator store purge account:…                 # end every hold of the account, and its grace
pp-node-plus operator store reports                         # reports of public blobs, newest first
pp-node-plus operator store dismiss <blob_id>               # drop a blob's reports, keeping it
pp-node-plus operator store withhold <blob_id> [--delete]   # stop serving it; --delete deletes its bytes too
pp-node-plus operator store unwithhold <blob_id>            # serve it again
```

The node never reads what a blob holds: an account's blobs are sealed by its app. A public blob (`anyone_by`) is the
one kind a stranger can report; `withhold` answers its reads and new holds with `blob_withheld`, and the mark stays
after `--delete`, so the same bytes are not taken back. `purge` is the tool for an account's blobs that are not public.
When the owner gives an end notice (the app's `end-set`), the status page says when the relay ends.

### Paying the relay

The owner's app may set the relay's offer, free or priced (pp-specs [`contracts/relay/PAYMENT.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/PAYMENT.md);
projects/relay-payment). A priced offer names a ledger network and the account paid; the relay takes it only on a
network it can read (a card in `payment_networks`, or the three `payment_*` settings). Then each friend's app asks for
a quote, pays it on the ledger with the quote's reference, and the relay credits the paid time once the transfer is in
a final block. Before that, a payment seen whole in blocks not yet final admits the account until an hour past the
newest such block's finality (pp-specs PAYMENT.md § Admitted before it is final): it may register, and what it is given
ends by then; nothing is credited until the block is final. A ledger node before pp-ledger lib-v4.5.0 can't read ahead,
and then nobody is admitted early. On a priced relay, registering and renewing a receipt need paid time from every account but the owner's,
and end no later than it. The relay reads the ledger only while a reference is open, every 20 seconds; it stops taking
payment on a network that is not the one its card names, or whose history is in doubt (the log says why, and
`operator payments reread` restarts it).

### Certifying the relay (`pp-node operator`)

With the node stopped and its PIN as for a start (`--pin`, `PP_PIN` or the kept PIN file; `--config`, `--profile` as usual), a
pp-node-plus certifies its relay (projects/node-relay NR012):

```bash
pp-node-plus operator self-certify --operator-key ~/relay-operator.json --owner account:…
                                                                           # one person: make the key, sign, install
pp-node-plus operator request --out relay.ppcard                           # for the operator app, or another signer
pp-node-plus operator install relay.ppcert                                  # what it signed
pp-node-plus operator link --addr /ip4/203.0.113.7/udp/443/adp/2            # the link for the app's "Add a relay"
pp-node-plus operator offers                                               # the offers the relay holds
pp-node-plus operator payments [--account account:…]                       # paid time, quotes, where each ledger is read
pp-node-plus operator payments reread <network> <pay_to> --from <height>   # read again from a block (after a rewind)
pp-node-plus operator ledger-certificate beacon-gen3.ppcert                 # a beacon certificate for the ledger reader
pp-node-plus operator members                                              # who is registered, and their standing
pp-node-plus operator remove account:…                                     # revoke one account here
```

`members` lists each registration: the account, its nickname, when this relay admitted it, its end, and whether it is
the owner, a member (it registers again and renews with no invite, 90 days at a time), revoked, or admitted under
another owner (projects/node-relay NR008: a new owner keeps no member it didn't admit; the relay records since when
its owner owns it in `<profile dir>/relay/relay-owner-since.json`; a file there it can't read stops the start, naming
it: repair it, or delete it to count every registration as admitted under the current owner). `remove` is the owner's revoke with
`delete_mail` 0: the account collects the mail waiting for it, takes no new mail, and needs a new invite to register
again. With the node stopped, no receipt revoke is issued and its kept mail and files go with their grace; the owner's
revoke from the app deletes them at once.

`request` writes the relay's public keys as a card (`.ppcard`, one `relay-host` entry; pp-specs
[`contracts/sharing/CARD.md`](https://github.com/people-post/pp-specs/blob/main/contracts/sharing/CARD.md)) named
`--name` (default "relay" and the start of its PeerId; 1 to 64 characters), signed by the relay's signing key, to a new
file (`--out` never overwrites) or stdout, and says that key's
fingerprint: read it to the operators, who compare it before they sign. `install` takes the certificate as a `.ppcert`
(pp-specs [`contracts/sharing/FILES.md`](https://github.com/people-post/pp-specs/blob/main/contracts/sharing/FILES.md),
kind `relay-certificate`) or in its text form (`#` lines, then base64).

`link` prints the relay's link, `pp-relay-v1:…` (pp-specs [`contracts/relay/LINK.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/LINK.md)),
alone on stdout: its relay id and PeerId from the installed certificate, up to four address hints, `--addr` or
else `mesh.advertise_multiaddrs`, and up to four `--relay <PeerId>`: relays holding the node's reservations, for a node
reached through them. Paste it into the app, or make a QR code of it. A running node names its relays itself, in its
claim code and in the link it answers to the claim.

`--owner` names the relay's owner in its certificate: that account registers without an invite and signs the invites
that admit everyone else (projects/node-relay NR008); a later run keeps it. `self-certify` makes the operator key the first time (refused inside the node's data folder; move it off the machine
after), and each later run signs the next certificate with it, for a new host key or after `install` of another. The
files are pp-specs [`contracts/relay/OPERATOR_FILES.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/OPERATOR_FILES.md).

**Provider receipts.** The relay's signing key (`<profile dir>/relay/signing.seed`, made by `request` or
`self-certify`) signs its owner's provider receipts (pp-specs [`contracts/relay/PROVIDER_RECEIPT.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/PROVIDER_RECEIPT.md)) when the certificate certifies it and the
owner's account card, registered at the relay, lists the relay in `owned_relays`; the start log says whether it can.
Otherwise registration answers without a receipt, as before, and a renewal `registrar_unavailable`. Nothing to
configure.

**Payments.** `offers` prints each offer the relay holds (to friends, or to anyone): when it was issued, its price and
where it is paid, its limits, and the record as the owner signed it. `payments` prints each account's paid time, the
quotes kept (pending, credited or ended) and, for each account paid on a ledger, the block the relay reads from next;
`--account` narrows it to one account. When the ledger's history was in doubt, the relay stops counting on that
network; once a person has looked, `payments reread` sets where it reads from, and the next start reads from that
block without checking the one before. A transfer already counted is never counted again. Neither changes the offer:
that stays the owner's app's, which holds the key.


## pp-node relay identity

**Where its registration comes from:** on a built-in backend (prod, staging, dev) the backend's own, compiled into
the build; a `registration` section in the file is ignored there, and pp-node says so at start (a WARNING naming the
backend). On a custom backend (`backend.env: "custom"`) the file's `registration`, as for `relay` and `directory`.
Either way `PP_NODE_REGISTRATION_BASE_URL` / `PP_NODE_REGISTRATION_RELAY_ID` win, applied after the file.

The relay a node registers at (`registration.base_url`; registration, heartbeat) is addressed by its origin **and its
relay id** (the hash of its founding operator set: pp-specs
[`contracts/relay/CERTIFICATE_V2.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/CERTIFICATE_V2.md)): `registration.relay_id`
(`PP_NODE_REGISTRATION_RELAY_ID`, `relay:…`). Every signed call names the PeerId of the transport key that relay's
certificate names; the node keeps the highest certificate it sees (the build's, the relay's `relay-identity`). With the compiled prod registration URL and no `relay_id`, the compiled `PP_RELAY_ID_PROD` is used,
and the build's prod certificate (`config/relay-certs/prod.cert`) is the floor, so the node can sign before its first
fetch; a node on another relay (staging, dev, a lab) names that relay's id (from its relay link, the part after `#`, or
`GET <base>/v1/relay-identity` read once by the operator). The compiled URL is matched however it is spelled (a
trailing `/`, case, `:443`): e.g. `PP_NODE_REGISTRATION_BASE_URL=https://api.pp.peoplepost.org/api/relay` takes the
compiled relay id when that build's `PP_API_URL_PROD` is `https://api.pp.peoplepost.org`. A release build with no relay
id for its registration URL **does not register** (nor send heartbeats): it logs an ERROR naming
`registration.relay_id (PP_NODE_REGISTRATION_RELAY_ID)` at start, and each publish attempt fails; so does any build
whose relay id is the placeholder `pending` (that environment's operator set is not made yet) or not of the form. The
mesh keeps running. A developer build (Debug, or `PP_DEV_TOOLS`) pins an unnamed relay's first valid
certificate instead and logs a warning. A relay that serves another relay's certificate, none valid, or one not listing
its origin gets no relay call (logged as an ERROR, `relay identity mismatch`) until it proves its address again; a
higher certificate (a new transport key) is adopted at the next check or after a `wrong_audience`; the mesh keeps running. The pin is kept in the data directory (`relay_pins.json`). A relay newer than the
node answers its registration or heartbeat `426 client_upgrade_required`: one ERROR per relay per run, `this pp-node is
too old for the relay at <origin>: upgrade it` (no generic failure each period), and both are tried again once a day
(likewise after `400 relay_upgrade_required`: that relay is older than the node); upgrade the node. While a relay's
`426` holds, the node makes no registration or heartbeat call there for 24 hours, then tries once a day, and the
owner's page says an update is due (projects/home-node HN011). The node reads no `client-compat` of its own: the
`426` says the same at the moment it matters.

**Draining the node itself:** on a loopback status bind the same `POST /control/state` works with or without the heartbeat. `draining` (or `retiring`) makes every service take nothing new and say `draining` in its replies: phones park elsewhere, new calls go to other nodes, and what the node already serves goes on until it stops. `active` lifts it (unless the heartbeat has reached `retiring`). Use it before a planned restart.

JSON remains the durable seed profile (caps, budgets, pricing). Env is for secrets and per-instance overrides (Compose/Kubernetes). Implementation: `src/app/NodeEnvOverlay.*`.

**Media relay terms** (file only; pp-specs mesh-node-boundary MB005): what the node's media relay states in each quote, set when the mesh starts.
- `mesh.pricing.media_relay.rate`: the price per unit; `0` (the default) is free. The quote's label follows it, `volunteer` at 0 and `paid` above; `mesh.pricing.media_relay.mode` is not read.
- `mesh.media_relay_budget.default_per_user_up_bps` / `_down_bps`: the bandwidth a quote states per participant.
- `mesh.media_relay_budget.max_session_up_bps` / `_down_bps`: the bandwidth a quote states per session.
- Any of these unset or `0` keeps the mesh's default (500 kbit/s up and 2 Mbit/s down per participant, 4 and 8 Mbit/s per session). `node_capacity_up_bps` / `_down_bps` are not read.

Before pp-node lib-v2.10 (MB005) none of these reached a quote: every relay quoted volunteer, rate 0, at the defaults.

**Who the media relay serves** (`mesh.media_relay_strangers`, `PP_NODE_MEDIA_RELAY_STRANGERS` over it): the media
relay carries group calls; this says whom it takes new calls from.
- `always` (the default, and what a node that does not set it does): everyone it can reach, as before.
- `never`: the devices of the relay's owner and members (the accounts registered at its relay and not revoked, each
  with the devices its card lists while its registration holds), and the people in a call it already carries, who join
  that call through it. Nobody else is quoted. A node without the relay role has no members: under `never` its media
  relay takes no new calls.
- The node reads its members at start and once a minute after: a member added is served within a minute, and one
  removed is refused from its next quote within a minute; a call already under way goes on. A failed read keeps the
  members as they were (it never opens the relay to everyone, nor empties it). A device dropped from a member's card may
  still be served while that member's registration holds.
- Under `never`, from the mesh's start until the node applies this setting (a short moment while it starts its
  services) the media relay runs on the mesh's default and may take a new call from anyone; from then until its members
  are first read, a few seconds, it takes no new calls. While it takes none it refuses each quote, but the node's DHT
  record and its directory row still list the media relay, so devices may still ask it.
- Any other value refuses the start, naming the setting. `/status` says whether the media relay is serving (`media_relay`);
  the log says how many member devices it serves each time that changes.

**Initiation floor:** top-level `initiation_floor` (integer `pp_credit` minor units, default `0`) seeds `LocalIdentity.initiation_floor` when the identity value is still `0`. No Me UI yet — set in `config.json` for testing. It is published in the account card (version 3), which the relay takes at registration and reads strangers' price from; a sibling device's newer card sets it too.
