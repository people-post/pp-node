# The node lab

What a node does for others, on real sockets, NATs and time, and between this build and released ones — which the
in-process tests cannot show. Why and how it was decided: [projects/node-lab](../../projects/node-lab/) (NL001–NL009).
Run nightly on `main` (`.github/workflows/lab-nightly.yml`); informational for its first two weeks (NL007), then read
before a release candidate.

- **The node is the real binary** (NL002): `pp-node` or `pp-node-plus` from this build (or a release's tarball),
  started as an operator starts it — its environment (`PP_NODE_*`, `PP_PIN`), its data folder
  (`LAB_OUT/<run>-<name>/`), `pp-node-plus operator self-certify` for the relay's certificate — and read from outside
  (NL009): `/healthz`, `/status`, `/metrics` (inside its namespace), its log, its data folder. A node is ready when
  `/healthz` answers; it is stopped with `SIGTERM`, and the exit code and the time the stop took are kept.
- **`pp-node-lab-client`** (`src/app/tools/lab-client/`, NL006; built with the binaries when this repository is the
  top-level project, `-DPP_NODE_BUILD_LAB=ON` otherwise): a device. An Amp stack on a real UDP socket, the mesh's
  circuit client, and the relay protocol's calls over Amp (`/pp/rpc/relay/1.0.0`, one channel per call) signed with
  pp-cpp-core's builders under an account whose keys come from `--account-seed`; the device key is its own. A bridge
  opened to it is answered on the lab's echo protocol (`/test/node-lab-echo/1.0.0`: every frame back; a bridge's first
  frame, `hello:<PeerId>`, names the dialer). A parked device holds its reservation 30 s and renews it every 10 s, as
  the mesh's rendezvous does.

  Commands on stdin, answers on stdout, one JSON object per line; every answer has `ok`, and `error` when not. The
  lines are the lab's contract (NL004): commands and fields are added, never renamed or removed, so a released client
  answers every newer lab. A relay call answers the binding's `status` and the contract's `code` (pp-specs
  `contracts/relay`), so a scenario asserts on the names, never on wording.

  | In | Out |
  |---|---|
  | `{"cmd":"endpoint","peer":P,"multiaddr":M}` | `{"event":"endpoint","ok":…}` (an address under a PeerId; every one given is kept) |
  | `{"cmd":"dial","peer":P,"timeout_ms":N}` | `{"event":"dial","ok":…,"ms":…}` (a direct association; a scenario may expect it to fail) |
  | `{"cmd":"park","node":P}` | `{"event":"park","ok":…,"ms":…}` (associate, keep the link warm, hold a reservation: reachable through the node) |
  | `{"cmd":"bridge","node":P,"to":Q,"multiaddr":M,"timeout_ms":N}` | `{"event":"bridge","ok":…,"tunnel":T,"ms":…}`, or `code` (the circuit's refusal, `target_not_reserved`, …; `timeout` for the client's own wait). By PeerId only when `multiaddr` is absent; ok once the hello came back |
  | `{"cmd":"bridge_echo","tunnel":T,"count":N,"size":B,"timeout_ms":N}` | `{"event":"bridge_echo","ok":…,"sent":…,"received":…,"max_rtt_ms":…}` |
  | `{"cmd":"bridge_close","tunnel":T}` | `{"event":"bridge_close","ok":true}` (a bridge it opened, or one opened to it) |
  | `{"cmd":"bridges"}` | `{"event":"bridges","open":[{"tunnel":…,"peer":…,"inbound":…}]}` |
  | `{"cmd":"snapshot"}` | `{"event":"snapshot","links":[{"peer","kind","last_rx_age_ms"}],"channels":{protocol:count},"parked_relays":…}` |
  | `{"cmd":"relay_identity","node":P}` | `{"event":"relay_identity","ok":…,"relay_id":…,"owner":…,"amp":…,"certifies_peer":…}` (the certificate checked as an app checks it) |
  | `{"cmd":"card","owned_relays":[R]}` | `{"event":"card","ok":true}` (this account's card, sent with each `relay_register`) |
  | `{"cmd":"invite","for":A,"relay":R}` | `{"event":"invite","ok":…,"invite":…}` (`relay`: default the last `relay_identity`'s) |
  | `{"cmd":"grant","to":A}` | `{"event":"grant","ok":…,"grant":…}` |
  | `{"cmd":"relay_register","node":P,"invite":I,"receipt":R}` | `{"event":"relay_register","ok":…,"status":…,"code":…,"receipt":{…},"until":…}` (`register_start`, then `register`; `invite`, `receipt` optional) |
  | `{"cmd":"receipt_renew","node":P}` | `{"event":"receipt_renew","ok":…,"status":…,"code":…,"receipt":{…}}` |
  | `{"cmd":"invite_revoke","node":P,"account":A,"delete_mail":B}` | `{"event":"invite_revoke","ok":…,"status":…,"code":…,"receipt_revoke":{…}}` |
  | `{"cmd":"send","node":P,"to":A,"size":B,"grant":G}` | `{"event":"send","ok":…,"status":…,"code":…}` |
  | `{"cmd":"poll","node":P,"cursor":C}` | `{"event":"poll","ok":…,"records":[{"sender","size","index_key"}],"cursor":…}` |
  | `{"cmd":"ack","node":P,"cursor":C}` | `{"event":"ack","ok":…,"status":…,"code":…}` |
  | `{"cmd":"watch","node":P}` | `{"event":"watch","ok":…}`; then `{"event":"mail"}` per new mail and `{"event":"watch_end","reason":…}` |
  | `{"cmd":"quit"}` | `{"event":"quit","ok":true}`, then exits 0 |

  An unknown command is answered `{"event":<it>,"ok":false,"error":"unknown command"}`. Flags: `--port N`,
  `--account-seed <64 hex>` (none: a random account), `--seed <multiaddr>` (repeatable: nodes it knows). It prints
  `{"event":"ready","ok":true,"peer_id":…,"account":…,"listen":[…]}` first; its log (stderr) names each command.

  Later, with the scenarios that need them (DESIGN § The lab client): `media_quote`, `media_attach`, `media_send`,
  `media_stop`, `media_stats`, `media_detach` (N3), `receipt_revoke` and `clear` (N4).
- **The machinery is pp-cpp-amp's** (`tools/lab` there, at pp-node's pin in `cmake/PpPins.cmake`; the build fetches
  it): `netlab.py` (namespaces, NAT and core routers, netem, conntrack, the scenario), `labnode.py` (drives a JSON-lines
  process), the container (`Dockerfile`) and `nightly_issues.py`. Nothing is copied here. Here: `lab.py` (`PpNode`,
  `LabClient`, `NodeScenario`, the shapes, the scenarios, `VERSIONS`) and `run.sh`. The node needs nothing past the
  base image, so there is no container layer of its own.

`tools/lab/run.sh <bin dir> [--old-node <dir>] [--old-client <pp-node-lab-client>] [--repeat N] [scenario …]` (needs
Docker). `<bin dir>` holds `pp-node`, `pp-node-plus` and `pp-node-lab-client` (`build/src/app/node`); `BUILD_DIR` says
which build fetched Amp's machinery (default `build/`), or `LAB_LIB` points at it. Logs, the nodes' data folders,
each NAT router's conntrack table when a run failed, and `summary.json` go in `LAB_OUT` (default `./lab-out`). With
`--old-node` (a release's unpacked tarball) or `--old-client`, each scenario in `VERSIONS` runs again once per line
there, the named processes from the older side (`N1@old-node`, `N1@old-a`, …); a run whose older side does not exist
is not run, and the log says so. The version runs need the container on the release's base (`LAB_BASE_IMAGE=ubuntu:24.04`
off the hosted runner).

| Scenario | Shape | Expect |
|---|---|---|
| N1 | A public `pp-node` (circuit relay on) on the routed internet; devices A and B each behind its own symmetric NAT, on the two edges | B (and A) park on the node. A's direct dial to B (B's router's address, B's LAN address) fails within 10 s. A bridges to B by PeerId only within 5 s; 50 echoes of 1 KiB come back, none lost; B shows the bridge inbound from A. A bridge to a PeerId the node does not know is refused (`target_not_reserved`), not timed out. After both close the node holds no bridge (`pp_circuit_relay_tunnels`), the reservations stay, and a new bridge opens and carries bytes |
| N1-cold | N1's | N1 without A's park: B parks; A associates with the node and nothing keeps its link warm but its circuit requests. Idle 7 s (past Amp's 5 s liveness window), A bridges to B by PeerId only within 5 s; 50 echoes of 1 KiB come back. Idle 7 s again, A bridges to a PeerId the node does not know: `target_not_reserved` (after the node's 6 s far-leg wait), not a closed channel. After A closes the node holds no bridge, B's reservation stays. `summary.json` keeps A's link to the node (`last_rx_age_ms`) before each request and the refusal's `ms` |
| N2 | A public `pp-node-plus` (relay role on), self-certified with owner O; O behind a cone NAT, I (an invitee) behind a symmetric one, S (a stranger) behind another cone NAT | Each `relay_identity` names the relay and O, serves Amp, certifies the PeerId. O registers with a card listing the relay: 200, a receipt of at most 7 days, not past the registration. I and S without an invite: `invite_required`; I with O's invite: 200 and a receipt; I renews: a later receipt. I watches; O sends with I's grant: 200, `mail` within 2 s, I polls the record (sender O, its size) and acks. Restarted with the signing key moved aside: renew `registrar_unavailable` (503), poll still answers, mail kept; key back, restarted: renew 200, both registrations kept. O revokes I's invite: a receipt revoke; I's renew `receipt_revoked`; I still collects; a new send to I is refused (`recipient_not_registered`). `pp_relay_calls_total` moved for each op with its outcome; the node stops in order on `SIGTERM` within 10 s |

Versions (`VERSIONS` in `lab.py`): N1 with the node older, with A older, with A and B older; N1-cold with the node
older, with A older; N2 with the node older
(once a release carries `pp-node-plus`), with I older, with O older. The client's runs start with the first release
that has it.

## What it found (2026-12-11, its first runs)

- **A cold link did not live to hear a refusal of an unknown PeerId** (fixed in pp-cpp-mesh v13.4). A device whose
  only traffic with the node is a pending bridge has a cold link (no keepalive either way), which Amp drops after its
  5 s liveness window; the node's answer to a bridge to a PeerId it does not know comes after its 6 s far-leg wait
  (pp-cpp-mesh's `kCircuitServeDialFarLegWaitMs`). Such a device saw its channel close at 5 s, not
  `target_not_reserved` at 6 s. Since pp-cpp-mesh v13.4 (on pp-cpp-amp v9.4's `ChannelSession::SetKeepaliveTier`) a
  circuit request holds the link warm until answered, at each end on its own, so a new device is covered by an older
  node too. N1-cold checks it (with v10.1.0's `pp-node` too); N1's A still parks, as an app's devices park on their
  seed.
- **A park is a lease.** A reservation lasts what its request asks (at most a minute); a device that does not renew it
  is let go, and a later bridge to it is refused. The client renews as the mesh's rendezvous does.
- **A revoked invitee still counts as registered** (`pp_relay_registrations`): it is kept, collect-only, until its
  registration ends, so the gauge stays at 2 after the revoke.

N1 passes with v10.1.0's `pp-node` too (its release reads the PIN as `PP_BROWSER_PIN`; the lab sets the name each
release reads). Next (projects/node-lab PHASES): N3 (media relay) and N5 (a), to retire `docker-compose.hard-lab.yml`.
