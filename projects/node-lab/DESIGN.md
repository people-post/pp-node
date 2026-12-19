# The node lab — design

**Status:** NL001–NL009 accepted (Hongwei, 2026-12-11). First cut built: the client, `tools/lab`, N1 and N2, the
nightly; then N3's seats and the old seat ([CURRENT_STATE.md](CURRENT_STATE.md)); the client's commands as built are in
[tools/lab/README.md](../../tools/lab/README.md).  
**Date:** 2026-12-11  
**Related:** pp-cpp-amp's [`tools/lab`](https://github.com/people-post/pp-cpp-amp/tree/main/tools/lab) (the machinery),
pp-cpp-mesh's [`tools/lab`](https://github.com/people-post/pp-cpp-mesh/tree/main/tools/lab) and pp-cpp-comms'
[comms-lab](https://github.com/people-post/pp-cpp-comms/tree/main/projects/comms-lab) (the same pattern),
[docs/TESTING.md](../../docs/TESTING.md)

## The machinery (NL001)

**From pp-cpp-amp, at pp-node's pin** (`cmake/PpPins.cmake`, v9.4.0 today, which has all of it): `netlab.py`
(`Topology`: namespaces, bridges, `router(…, nat="cone"|"symmetric")`, `core`, `routed_internet`, `netem`,
`conntrack`; `Scenario`; `run`), `labnode.py` (`LabNode`: a JSON-lines process), the container (`Dockerfile`: the
host's distribution plus iproute2, nftables, conntrack, python3) and `nightly_issues.py`. The build fetches pp-cpp-amp
anyway (`cmake/PpCppAmp.cmake`), so `run.sh` finds them at `${BUILD_DIR:-build}/_deps/pp_cpp_amp-src/tools/lab`, or at
`LAB_LIB` (a sibling-mode build, which adds a local checkout instead). Nothing is copied into this repository.

**Here, in `tools/lab/`:**

- `lab.py`: `PpNode` (the real binary in a namespace, [below](#the-node-in-the-lab-nl002-nl009)), `LabClient`
  (`labnode.LabNode` for `pp-node-lab-client`), `NodeScenario` (Amp's `Scenario` with `server()` and `client()`, each
  from this build or an older one), the shapes, the scenarios, `VERSIONS`, and a `main()` with the version flags (as
  comms' `lab.py` has; Amp's `run()` takes one binary).
- `run.sh <bin dir> [--old-node <dir>] [--old-client <pp-node-lab-client>] [--repeat N] [scenario …]`: `<bin dir>` holds
  `pp-node`, `pp-node-plus` and `pp-node-lab-client` (a build's `build/src/app/node`); it builds Amp's container image
  and runs `lab.py` in it, privileged, with the binaries mounted read-only under `/lab/bin` and the output folder
  (`LAB_OUT`, default `./lab-out`) at `/lab/out`.
- No container layer of its own: the node needs nothing past the base image (its own image adds only
  `ca-certificates`, which the lab does not use). If a build ever does, `tools/lab/Dockerfile` adds it on Amp's
  `pp-lab`, as comms' does.
- `README.md`: how to run it, the client's commands, the scenarios table, what the lab found.

**What a run leaves** in `LAB_OUT`: `summary.json` (Amp's: per run `ok`, `seconds`, `failures`, `results`), each
process's log (`<run>-<name>.log`), each node's data folder (`<run>-<name>/`: its stores, its lock, the relay's
files), and each NAT router's conntrack table when a run failed.

**The nightly** (`.github/workflows/lab-nightly.yml`, from comms' and the mesh's): every night on `main` (`53 9 * * *`,
past the others'), on `ubuntu-24.04`, never on pull requests; `workflow_dispatch` with `scenarios`, `repeat` (3) and
`old_tag`. Steps: check out with tags; the build's dependencies (the `node-editions` job's); configure Release and
build `pp-node`, `pp-node-plus` and `pp-node-lab-client`; fetch the older side and build the old seat at the mesh pin
before the last move ([Versions meet](#versions-meet-nl004); `old_seat_mesh` names another);
`run.sh` with `--repeat 3`; keep `lab-out` as an artifact (14 days); on a scheduled run, `nightly_issues.py
lab-out/summary.json` (`issues: write`): an issue labelled `lab-nightly` per failing scenario, closed when it passes.
Informational for two weeks, then soft-required before a release candidate (NL007).

## The node in the lab (NL002, NL009)

`PpNode` starts the binary as an operator would, in its namespace, and reads it from outside:

- **Its environment:** `PP_NODE_DATA_DIR=/lab/out/<run>-<name>`, `PP_NODE_AMP_UDP_PORT=4001` (netlab's port),
  `PP_NODE_STATUS_ADDR=127.0.0.1:18518` (inside its namespace), `PP_NODE_IDENTITY_SEED` (a fixed PeerId per name, so
  logs read the same every night), `PP_NODE_ADVERTISE_MULTIADDRS` (its address in the shape),
  `PP_NODE_MESH_PUBLISH=0` (the container has no internet: nothing to register with or publish to),
  `PP_NODE_BOOTSTRAP_PEERS` when the scenario gives it seeds, and the scenario's services (`PP_NODE_CAP_*`,
  `PP_NODE_RELAY_ENABLED`, `PP_NODE_MAILBOX_*`, `PP_NODE_CAPACITY_*`). Nothing else differs from a deployment.
- **The relay's certificate:** `pp-node-plus operator self-certify --operator-key /lab/out/<run>-operator.key --owner
  account:<owner>` on its data folder, as a person running their own relay does (node-relay NR012), before the
  first start (the command opens the profile, making its identity from `PP_NODE_IDENTITY_SEED`).
- **Ready** when `/healthz` answers; `PpNode.status()` and `PpNode.metrics()` read `/status` (`peer_id`,
  `listen_addrs`, `edition`, `services`, `circuit_relay`, `media_relay`, `dht_stats`) and `/metrics` (the relay role's
  `pp_relay_calls_total{op,outcome}`, `pp_relay_registrations`, `pp_mailbox_*`; the mesh's relay counters) through
  `ip netns exec`.
- **Stop:** `SIGTERM`, then the exit code and the time the orderly stop took; `kill()` (`SIGKILL`) and `restart()`
  (the same data folder and seed) for the lifecycle scenarios. The log is its stderr.

## The lab client (NL002, NL006)

`pp-node-lab-client` is a device: an Amp stack on a real UDP socket (the probe's `AmpPeer`, made long-lived), the
mesh's `CircuitClientCoordinator` and `MediaRelayClientCoordinator`, and the relay calls over `/pp/rpc/relay/1.0.0`
(one channel per call, as AMP.md says), signed with pp-cpp-core's builders (`RegistrationSignPayload`,
`RelaySignBytes`, `RelayMailboxSignPayload`, `RelayGrantSigner`) under an account whose keys come from a seed, as the
relay role's tests make them. It always answers the lab's echo protocol (`/test/node-lab-echo/1.0.0`) on a bridge
opened to it.

Flags: `--port N`, `--account-seed <hex>` (the account; the device key is its own), `--seed <multiaddr>`
(repeatable: nodes it knows). It prints `{"event":"ready","peer_id":…,"account":…,"listen":[…]}` first; its log
(stderr) names each command. Commands on stdin, answers on stdout, one JSON object per line; every answer has `ok`,
and `error` when not. The lines are the lab's contract (NL004): commands and fields are added, never renamed or
removed.

| In | Out |
|---|---|
| `{"cmd":"endpoint","peer":P,"multiaddr":M}` | `{"event":"endpoint","ok":…}` (a known address under a PeerId) |
| `{"cmd":"dial","peer":P,"timeout_ms":N}` | `{"event":"dial","ok":…,"ms":…}` (a direct association; a scenario may expect it to fail) |
| `{"cmd":"park","node":P}` | `{"event":"park","ok":…}` (associate with a node and keep the link warm, as a device that can only be reached through it) |
| `{"cmd":"bridge","node":P,"to":Q,"multiaddr":M,"timeout_ms":N}` | `{"event":"bridge","ok":…,"tunnel":T,"ms":…}` (a circuit to Q through the node; by PeerId only when `multiaddr` is absent) |
| `{"cmd":"bridge_echo","tunnel":T,"count":N,"size":B,"timeout_ms":N}` | `{"event":"bridge_echo","ok":…,"sent":…,"received":…,"max_rtt_ms":…}` |
| `{"cmd":"bridge_close","tunnel":T}` | `{"event":"bridge_close","ok":true}` |
| `{"cmd":"bridges"}` | `{"event":"bridges","open":[{"tunnel":…,"peer":…,"inbound":…}]}` (the bridges this device holds, opened to it too) |
| `{"cmd":"media_quote","node":P,"session":S,"participants":N,"data":B,"receive_only":B,"publishers":B}` | `{"event":"media_quote","ok":…,"session":S,"quote":Q,"data":…,"video_levels":[…],"publishers":…}`, or `code` (`data`: the data track; `publishers` offered unless false, answered only by a client whose mesh has it, v13.5) |
| `{"cmd":"media_attach","node":P,"session":S,"stream":N,"subscribe":[N],"receive_only":B,"quote":Q}` | `{"event":"media_attach","ok":…,"seat":…,"quote":Q,"publishers":…,"ms":…}`, or `code` (quotes first unless `quote`; a seat at a time, a new attach replaces it) |
| `{"cmd":"media_subscribe","streams":[N]}` | `{"event":"media_subscribe","ok":…}` |
| `{"cmd":"media_send","interval_ms":N,"size":B}`, `{"cmd":"media_stop"}` | a frame every N ms on its `stream` from a thread of its own / stop: `"sent"` |
| `{"cmd":"media_stats"}` | `{"event":"media_stats","attached":…,"ended":…,"tx":…,"rx":{stream:{"frames":…,"max_gap_ms":…,"lost":…,"heard_ms":…}},"publishers":[N],"publisher_events":[{"stream","joined","ms"}]}` (counted from the last `media_stats`; `heard_ms` from the last attach; `publishers`: who else publishes as the relay told it, with its mesh's v13.5) |
| `{"cmd":"media_detach"}` | `{"event":"media_detach","ok":…}` |
| `{"cmd":"relay_identity","node":P}` | `{"event":"relay_identity","ok":…,"relay_id":…,"owner":…,"amp":…}` (the certificate checked as an app checks it: it serves Amp and certifies the PeerId dialled) |
| `{"cmd":"card","owned_relays":[R]}` | `{"event":"card","ok":true}` (this account's card, with `owned_relays`: ownership's card half) |
| `{"cmd":"invite","for":A}`, `{"cmd":"grant","to":A}` | `{"event":"invite","invite":…}`, `{"event":"grant","grant":…}` (signed by this account) |
| `{"cmd":"relay_register","node":P,"invite":I,"receipt":R}` | `{"event":"relay_register","ok":…,"status":…,"code":…,"receipt":{"expires_at":…},"until":…}` (`register_start`, then `register`; with the card; `invite` and `receipt` optional) |
| `{"cmd":"receipt_renew","node":P}` | `{"event":"receipt_renew","ok":…,"status":…,"code":…,"receipt":{…},"until":…}` |
| `{"cmd":"offer_set","node":P,"price":N,"network":L,"pay_to":A,"relay":R}` | `{"event":"offer_set","ok":…,"status":…,"code":…}` (the owner's offer to friends, signed by this account; `pay_to` with a price above 0; `relay`: default the last `relay_identity`'s) |
| `{"cmd":"pay_quote","node":P,"periods":N,"invite":I}` | `{"event":"pay_quote","ok":…,"status":…,"code":…,"quote":{…}}` (`periods` 0 reads the account's quote; `invite` optional) |
| `{"cmd":"invite_revoke","node":P,"account":A,"delete_mail":B}` | `{"event":"invite_revoke","ok":…,"status":…,"code":…,"receipt_revoke":{…}}` |
| `{"cmd":"receipt_revoke","node":P,"record":R}` | `{"event":"receipt_revoke","ok":…,"status":…,"code":…}` (anyone may hand in an owner's revoke) |
| `{"cmd":"send","node":P,"to":A,"size":B,"grant":G}` | `{"event":"send","ok":…,"status":…,"code":…}` |
| `{"cmd":"poll","node":P,"cursor":C}` | `{"event":"poll","ok":…,"status":…,"code":…,"records":[{"sender":…,"size":…}],"cursor":…}` |
| `{"cmd":"ack","node":P,"cursor":C}`, `{"cmd":"clear","node":P}` | `{"event":"ack"\|"clear","ok":…,"status":…,"code":…}` |
| `{"cmd":"watch","node":P}` | `{"event":"watch","ok":…}`; then `{"event":"mail"}` per new mail and `{"event":"watch_end","reason":…}` |
| `{"cmd":"snapshot"}` | `{"event":"snapshot",…}` (links: peer, kind; channels) |
| `{"cmd":"quit"}` | exits 0 |

A relay call answers the binding's `status` and the contract's `code` (pp-specs `contracts/relay`), so a scenario
asserts on the names the contract gives (`invite_required`, `registrar_unavailable`, `receipt_revoked`, `busy`,
`rate_limited`, …), never on a message's wording.

## The network shapes

Amp's addresses: the "internet" is 11.0.0.0/16, public to Amp and the mesh, never leaving the container; every process
listens on 4001.

| Shape | Built from | Used by |
|---|---|---|
| **Public node** | `routed_internet()`: edges A and B, two core routers between; the node on `mid` (11.0.0.10, `service_routes`), a second at 11.0.0.11 where a scenario needs two | N1–N6 |
| **Device behind a NAT** | a `router(…, nat="symmetric"\|"cone")` on edge A or B, the device on its LAN (192.168.x.0/24) | every device |
| **Many /24s** | one core router with a /24 per node (a DHT bucket admits two per /24), no NAT | N5's DHT |
| **Home node** | the node itself behind a cone NAT router on an edge, its seeds public | N6's rebinding |
| **Impaired link** | `netem` on a device's access link, both ways (its own egress and its router's towards it): `lossy` (3 % loss, 75 ± 15 ms), `asym` (one side 5 %, 150 ± 20 ms), `narrow` (`tbf` 512 kbit) | N1 later, N3 |
| **Cut** | nftables on a device's router forwarding no UDP datagram, then removed (in the device's own namespace an output drop fails its sends there and then, which no cut on the way does) | N3, N6 |

The compose labs' profile names (`lossy`, `asym`, `bw`) keep their numbers here, so their history still reads.

## The scenarios

**First cut: N1 and N2** (NL003), and N1-cold, N1 without A's park. Each runs three times a night; the marked ones
also run between versions.

| Scenario | Shape | Checks | Versions |
|---|---|---|---|
| **N1 Circuit relay through NATs** | Public node (`pp-node`, circuit relay on); devices A and B each behind its own symmetric NAT, on edges A and B | B parks on the node (A too, as an app's devices park on their seed). A dialling B directly (B's router's address, B's LAN address) fails within 10 s. A bridges to B **by PeerId only** through the node within 5 s; 50 echoes of 1 KiB come back, none lost; B shows the bridge inbound from A. A bridge to a PeerId the node does not know is refused, not timed out. After both close, the node holds no bridge (`/metrics`: `pp_circuit_relay_tunnels`), and a new bridge opens | node old; A old; A and B old |
| **N1-cold N1 without A's park** | N1's | B parks; A does not: it associates with the node, then nothing keeps its link warm but its circuit requests (pp-cpp-mesh v13.4 holds the link warm while a request waits, each end on its own). Idle 7 s (past Amp's 5 s liveness window), A bridges to B by PeerId only within 5 s; 50 echoes of 1 KiB come back. Idle 7 s again, A bridges to a PeerId the node does not know: `target_not_reserved` arrives after the node's 6 s far-leg wait, not a closed channel. After A closes, the node holds no bridge and B's reservation still | node old; A old |
| **N2 The relay role: register → receipt → mailbox** | Public node (`pp-node-plus`, relay role on, self-certified with owner O); O's device behind a cone NAT, I's (an invitee) behind a symmetric one, S (a stranger) behind another cone NAT | Each device's `relay_identity` names the relay, its owner O, serves Amp and certifies the PeerId dialled. O registers with a card listing the relay (`owned_relays`): 200 and a receipt of at most 7 days, not past the registration. I without an invite: `invite_required`; with O's invite: 200 and a receipt. I renews: a later receipt, the registration kept to its end. I watches; O sends to I with I's grant: 200, I's watch says `mail` within 2 s, I polls the record (sender O, its size) and acks. The node restarted with its signing key moved aside: I's renew answers `registrar_unavailable` (503), I's poll still answers; key back, restarted: renew 200; registrations and mail kept over both restarts. O revokes I's invite: answered with a receipt revoke; I's renew: `receipt_revoked`; I still collects what was there (collect-only), and a new send to I is refused. `pp_relay_calls_total` moved for each op with its outcome; `pp_relay_registrations` 2 (a revoked invitee stays registered, collect-only) | node old (once a release carries `pp-node-plus`); I old; O old |
| **N3 Media relay** (built: the seats, `lossy`, the cut, the viewer, a vanished seat) | Public node (`pp-node`, media relay on); A, B behind symmetric NATs, C and a viewer V behind cone NATs; later a second node for the move | A quotes the session; A, B and C attach (a seat each, publishing streams 1, 2, 3, each subscribed to the others'), V attaches receive-only; A, B, C send a frame every 20 ms: each hears the two others (at least 90 % of what each sent, no gap past 250 ms), V hears all three and sends nothing (a receive-only seat refuses to), the node holds four seats in one session. B's link `lossy` for 20 s: at least 90 % of each publisher's frames arrive, both ways. B cut for 4 s: A and C never stop hearing each other; B's seat holds and hears both again within 5 s of the cut's end; B takes its seat again (the old one replaced, not counted twice) and hears both within 5 s, and they hear it. B cut for 8 s (`long_cut_8s`): the seat is kept at both ends, B hears both again within 5 s and they hear it. Both cuts are inside Amp's unanswered-send window (pp-cpp-amp v9.7.0, pp-cpp-mesh v13.8.0: 15 s for every role, the same at both ends; a link that sends and hears nothing back that long is probed and dropped 2 s later). V vanishes (killed, no detach): the node lets its seat go within 20 s (the window, its grace and a sweep; a released node before pp-cpp-amp v9.6.0: 55 s, the hot link's window). Every seat detached: no seat, no session; `pp_media_relay_*` counted the attaches and forwarded frames. **Later in N3:** the data track's repairs under `lossy` (`pp_media_relay_data_repairs_total`; the client's repair loop first); C on a `narrow` link; the session's seat limit (a serving node seats 32, pp-cpp-mesh's `kMediaRelayServeMaxParticipants`, not a desktop's 8: the 33rd refused at once); a session moved to the second node | node old; B old; B an old seat (pp-cpp-mesh's media relay crossing versions, [below](#versions-meet-nl004)) |
| **N3-pub `publishers` across versions** | N3's node; A, B behind symmetric NATs, C and a late seat D behind cone NATs | A, B, C attach (streams 1, 2, 3, each subscribed to the others'). A seat whose mesh has `publishers` (v13.5) offers it; the node answers it true, a node before it false, an old seat says nothing of it. Where answered: nobody is told of anyone before a frame; B starts sending and its stream joins at A and C on its first frame (within 2 s), never at B; then A's and C's join; D attaching late is told the full set (1, 2, 3) at once, as joins; B's detach is told as a leave. Where not answered: nothing is ever told. Either way every seat hears the others' frames (at least 90 %), the old seat too. **A vanished seat:** C killed (no detach): the node releases its seat (`pp_media_relay_participants` drops) and, where answered, A and D hear its stream leave, both within 20 s of the kill: the node sends to C, so its Amp (v9.7.0) probes the link after its 15 s unanswered-send window and drops it 2 s later, about 17 s. A released node before pp-cpp-amp v9.6.0 waits out a hot link's dead-peer window (2.5 × Amp's 20 s hot keepalive, about 44–50 s): within 55 s there. The times are kept in `summary.json` (`vanished_c`). Nothing is left when the seats go | node old (a); B an old seat (b) |
| N4 Limits, budgets, admission | N2's, with small settings (`PP_NODE_MAILBOX_MAX_RECORDS=5`, `PP_NODE_CAPACITY_BRIDGES=2`, …) | The sixth record to I: `busy`, accepted again after I clears; 121 sends in a minute from one sender: `rate_limited`; S's eleventh stranger send to I within the hour: `stranger_quota_exceeded`; a record over 128 KiB refused; the node's mailbox budget (`max_total_bytes`) reached: `busy` for everyone; a third bridge: refused while two are open. A node whose deploy profile refuses strangers refuses a stranger's bridge and accepts an allowed one, and its counters say so | — |
| N5 Discovery | (a) N1's; (b) many /24s: a seed (fixed identity) and 12 DHT nodes (`PP_NODE_CAP_DHT=1`, `PP_NODE_DHT_K=3`) | (a) A holds a stale address for B (an address B no longer has): the direct dial fails within its budget and the bridge by PeerId still lands. (b) The routing tables fill (`dht_stats`), the seed stops, and every node finds every other's record through the DHT (`/dht/find`, behind `PP_NODE_LAB_DHT_FIND`, NL009). Later: the directory, once a node's directory row is a client's path | — |
| N6 Lifecycle | (a) N1's and N3's at once, plus N2's accounts; (b) home node | (a) Under bridges, seats and watches, `SIGTERM`: an orderly stop within 10 s; restarted on the same folder with the same PeerId, devices bridge, attach and watch again within 10 s, registrations and mail intact; after `SIGKILL` too (the data-folder lock released, the stores open). (b) The home node's router drops its mappings and changes its public address: the node's links come back, `/status` shows the new address, and parked devices are reached through it again | — |
| N7 The ledger role | Optional (`--with-ledger <dir>`: pp-ledger's tools at the ledger pin); a node with `--ledger-role` among a beacon and a miner | The role serves pp-ledger's client on the node's address and the tip advances after a transaction (the N-LEDGER smoke's checks, on real sockets) | — |
| N8 Egress for a VPN | When pp-specs NS015's service is built | — | — |
| **N9 The store** (projects/store PHASES step 8) | Public node P (`pp-node`, circuit relay on); the store's node H (`pp-node-plus`, relay role on, self-certified with owner O, its store's budget 16 MiB) behind a symmetric NAT with a port forward, devices reaching it on its router's address; a second, K (the same, no forward), behind a symmetric NAT, reached only through P; O behind a cone NAT with a socket sized for bulk (8 MiB), I (an invitee) behind a cone NAT with the OS's default, C (an invitee at K) behind a symmetric NAT | O holds a blob of four chunks (pending, every chunk needed), puts it (complete) and gets it back, every byte matching. I holds the same blob without an upload (complete) and gets it with the default buffer (kept in `summary.json`, not judged, until this build pins pp-cpp-amp v9.10). A hold past the budget: `store_unavailable` `full`. `/status`'s `store` and `pp_store_*` count the blob once and its holds; H stops in order and, restarted, O gets the blob again. O and C reach K through P (Amp nested in a circuit: a carrier link); O registers there, C with O's invite; C's list is not served (`relayed`), a hold that needs an upload and a get are `store_unavailable` `relayed`. K's reach verdict (`relayed`, parked on P) is kept, not judged, until pp-cpp-mesh's dial-back uses a socket of its own | — (no release carries the store yet) |

Later, when their layer exists: a circuit through two nodes (the old ladder's multi-hop rows, once pp-cpp-mesh has a
multi-hop circuit); N1 under `lossy` and `narrow`; a node that serves both a relay role and heavy media at once.

## Versions meet (NL004)

- **Flags:** `--old-node <dir>` (a released `pp-node`, and `pp-node-plus` when that release has one) and
  `--old-client <pp-node-lab-client>` (a client built at a release tag). `VERSIONS` in `lab.py` says, per scenario,
  which processes take the older side, each way round, e.g. N1: `[{"node": "old"}, {"a": "old"}, {"a": "old", "b":
  "old"}]`; N1-cold: the node older, then A (each end holds A's link warm on its own). Each is a run of its own
  (`N1@old-node`, `N1@old-a`, …) in `summary.json`, so a failing pair opens its own issue. A version run whose older side does not exist (no `pp-node-plus` in that release, no client at that tag)
  is not run, and the log says so.
- **The older node** is the release's own binary: `gh release download <tag> --pattern 'pp-node*-linux-amd64.tar.gz'`,
  unpacked; the nightly takes the newest `vX.Y.Z` whose commit is not this one (v10.1.0 today: `pp-node` only, so N2's
  `node old` waits for the first release that carries `pp-node-plus`, node-relay NR5).
- **The older client** is built: `git worktree add --detach <tmp> <tag>` at the newest release tag that has
  `src/app/tools/lab-client`, configured with that tag's pins, target `pp-node-lab-client` only. None yet: the client
  arrives with this lab, so its cover starts at the first release after it.
- **The old seat** (`--old-seat <pp-node-lab-client>`): this commit's client built at an older pp-cpp-mesh tag, a device
  whose mesh is behind the node's when a pin moves the media relay's wire (`VERSIONS`' `"old-seat"`, e.g.
  `N3@old-seat-b`). `tools/lab/build_old_seat.sh <mesh tag> <build dir>` clones the tag into the build folder and
  configures with `-DPP_CPP_MESH_SOURCE_DIR` (every other pin this commit's), target `pp-node-lab-client` only, and
  prints the binary. The client's source builds at each mesh tag the lab crosses: what a newer mesh adds it reads only
  where the headers have it (`__has_include`), and the lines it adds are absent from an older seat's answers. Unlike
  `--old-client` it needs no release of pp-node: the seat is old in its mesh alone.
- **pp-cpp-mesh v13.5.0's `publishers`** (the media relay tells a seat who publishes in its session, negotiated in the
  quote as `data` is: a seat offers `publishers`, a relay that reads it answers it and then sends the op; a relay before
  it answers without the field and sends nothing, and a seat must not wait). Three checks, built as N3-pub and its
  version runs (results in [CURRENT_STATE.md](CURRENT_STATE.md)): **(a)** v10.1.0's released `pp-node` with seats at
  v13.5.0: each quote answers `publishers` false and the seats carry on (attach, subscribe, frames forwarded); **(b)**
  the node at v13.5.0 with a v13.4.0 seat (the old seat) and a v13.5.0 seat in one session: the new seat hears the old
  seat's stream join on its first frame (a relay learns a publisher from its frames), and the old seat keeps getting the
  frames it subscribed to; **(c)** node and seats at v13.5.0: each seat learns the session's publishers as they join
  (the full set at its attach, then each new stream) and leave (a seat detached; a seat lost, once the node drops its
  link: within 20 s with pp-cpp-amp v9.7.0, 55 s on a node before v9.6.0, checked by N3-pub), never its own. (a) is
  `N3-pub@old-node` (and `N3@old-node`), (b) `N3-pub@old-seat-b` (and `N3@old-seat-b`), (c) `N3-pub`.
- **One base image:** a release's binary is built on Ubuntu 24.04 (glibc 2.39, `packaging/pp-node/Dockerfile`), so
  version runs need the container on `ubuntu:24.04`: the hosted runner gives that; elsewhere `LAB_BASE_IMAGE=ubuntu:24.04`
  with this build made for it.

## What the compose labs become

Each compose lab is driven by the app's lab driver (its `--suite` names below). It retires when its scenarios pass
here (or in the lab that owns them, NL008) and the app's driver has dropped its suite; [PHASES.md](PHASES.md) says
when.

**`docker-compose.hard-lab.yml`** (peers on isolated nets, a dual-homed hop; suites `hard`, `hard-w2`, `hard-w3`):

| Scenario | Lands in |
|---|---|
| N-HARD-FORCE: circuit A→B via the hop, media both ways, direct fails | N1 (circuit, direct fails) and N3 (media) |
| B-HARD-MSG+CALL: chat during a call over the hop | pp-cpp-comms' lab (its next scenarios: a conversation's messages during a call) |
| N-HARD-LOSSY (`lossy`), N-HARD-BW (`bw`) | N3 (`lossy`, `narrow`), later N1 too |
| N-HARD-ASYM | nothing: retired 2026-09-30 (LOSSY kept its purpose) |
| N-HARD-STALE-ADDR | N5 (a) |
| N-HARD-SEED-ONLY: dial by PeerId via the hop | N1 (B parks; A bridges by PeerId only) |
| N-HARD-DIR, N-HARD-DHT, N-ADMIT-HARD (designed, not built) | N5 (directory later; DHT), N4 (admission) |
| Wave 4, multi-hop (designed) | later, a circuit through two nodes |
| Wave 6: N-HARD-MIX, N-HARD-SOAK; B-HARD-TEARDOWN, B-HARD-CONFLICT, B-HARD-MOBILE-LISTEN | N6 (a restart under load; the soak stays the N-SOAK smoke); the call rows to pp-cpp-comms' lab; the mobile listen profile to the app's |

**`docker-compose.hard-lab-cgnat.yml`** (three SNAT gateways, two public hops on 198.18.117.0/24; suite `hard-w5`):

| Scenario | Lands in |
|---|---|
| N-HARD-CGNAT-ISH: hop public only, A↛B | N1 |
| STACK: a product call through SNAT over the hop | pp-cpp-comms C2 |
| COLD-DIRTY: a cold reach with a dirty book and a forced dial miss | pp-cpp-comms C2 (the cold call); the miss's healing stays in the mesh's tests and its L3 |
| COLD-AWAIT: the offerer's uplink delayed | pp-cpp-comms' next scenarios (C2 under netem) |
| UPGRADE: relayed, punched, back to the relayed standby | pp-cpp-mesh L4 and L5, pp-cpp-comms C3 |
| FLIP: an address change mid-call fails over to the relay standby | pp-cpp-comms' next scenarios (its `network` command) |
| PRIVATE: a stranger's call stays relayed | pp-cpp-comms' next scenarios |
| GROUP-MOVE: a joiner who cannot reach hop1 moves the group to hop2 | the node side (seats on two nodes, a session moved) N3; the call's choice pp-cpp-comms' next scenarios (C8 covers a move on a relay's death) |
| BROADCAST: a broadcaster through the hop to two viewers | the node side (receive-only seats) N3; the broadcast itself pp-cpp-comms' next scenarios |
| The phases retired 2026-09-26 and 2026-09-30 (circuit, cold, punch, mobile, group, group-adjust, product, dirty) | nothing: their tests already pin them |

**`docker-compose.dht-lab.yml`** (a seed and 12 DHT nodes, each in its own /24; suite `dht`):

| Scenario | Lands in |
|---|---|
| The seed stops once the tables fill; every node finds every other's record | N5 (b) |
| A caller finds a callee's address through the DHT and calls it there | the app's lab (a product's call to an address it looked up) |

With them go `Dockerfile.hard-peer`, `Dockerfile.hard-gw`, `hard-gw-entrypoint.sh` and the probe's hard-lab modes
(NL006). **`docker-compose.relay-smoke.yml` stays** (NL005): it checks the packaged image from the host (L0–L2,
[IMAGE_SMOKE.md](../../packaging/pp-node/IMAGE_SMOKE.md)), not how the node behaves on a network.

## Where each path is checked

The old ladder's routing-mode map, by owner now:

| Path | In-process | On real networks |
|---|---|---|
| Direct | the mesh's tests | pp-cpp-mesh L1 |
| Punched | the mesh's tests | pp-cpp-mesh L2, L4, L5; pp-cpp-comms C3 |
| A circuit through a node | the mesh's circuit tests; this repo's hosting tests | **N1** (the real node); pp-cpp-mesh L3 (its lab node as relay); pp-cpp-comms C2 (a call over it) |
| The media relay's seats | the mesh's media relay tests | **N3**; pp-cpp-comms C7, C8 |
| The relay role over Amp | `capability:relay` and `capability:mailbox` tests, pp-specs' vectors | **N2**, **N4** |
| The DHT | the mesh's DHT tests | **N5** |

## Not in this lab

A product's behaviour (calls, chat, broadcasts, its GUI, push), which its own lab or the app's checks; capacity
curves, soaks and chaos on the packaged image, which stay smokes (N-CAP-*, N-SOAK, N-CHAOS); and any service that is
not public: the lab has no internet, so it names no deployment.
