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
  pp-cpp-core's builders under an account whose keys come from `--account-seed`; the device key is its own; and the
  mesh's media relay client, holding one seat at a time. A bridge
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
  | `{"cmd":"offer_set","node":P,"price":N,"network":L,"pay_to":A,"relay":R}` | `{"event":"offer_set","ok":…,"status":…,"code":…}` (the owner's offer to friends, signed by this account; `pay_to` with a price above 0; `relay`: default the last `relay_identity`'s) |
  | `{"cmd":"pay_quote","node":P,"periods":N,"invite":I}` | `{"event":"pay_quote","ok":…,"status":…,"code":…,"quote":{…}}` (`periods` 0 reads the account's quote; `invite` optional) |
  | `{"cmd":"invite_revoke","node":P,"account":A,"delete_mail":B}` | `{"event":"invite_revoke","ok":…,"status":…,"code":…,"receipt_revoke":{…}}` |
  | `{"cmd":"send","node":P,"to":A,"size":B,"grant":G}` | `{"event":"send","ok":…,"status":…,"code":…}` |
  | `{"cmd":"poll","node":P,"cursor":C}` | `{"event":"poll","ok":…,"records":[{"sender","size","index_key"}],"cursor":…}` |
  | `{"cmd":"ack","node":P,"cursor":C}` | `{"event":"ack","ok":…,"status":…,"code":…}` |
  | `{"cmd":"watch","node":P}` | `{"event":"watch","ok":…}`; then `{"event":"mail"}` per new mail and `{"event":"watch_end","reason":…}` |
  | `{"cmd":"media_quote","node":P,"session":S,"participants":N,"data":B,"receive_only":B,"publishers":B}` | `{"event":"media_quote","ok":…,"session":S,"quote":Q,"data":…,"video_levels":[…],"publishers":…,"mode":…,"ms":…}`, or `code` (the client's `MediaRelayErr`, snake case; `refused`; `timeout`). `publishers` (pp-cpp-mesh v13.5): offered unless false, and the relay's answer; a client at an older mesh neither offers nor answers it |
  | `{"cmd":"media_attach","node":P,"session":S,"stream":N,"subscribe":[N],"receive_only":B,"quote":Q}` | `{"event":"media_attach","ok":…,"seat":…,"quote":Q,"publishers":…,"ms":…}`, or `code`. Quotes first unless `quote` is given (then `publishers` is its quote's answer); `stream`: the one it publishes on; a new attach replaces the seat |
  | `{"cmd":"media_subscribe","streams":[N]}` | `{"event":"media_subscribe","ok":…}` |
  | `{"cmd":"media_send","interval_ms":N,"size":B}` | `{"event":"media_send","ok":…}`: an audio frame (channel 0, 120 B unless `size`) every N ms (20) on its stream, from a thread of its own, across reattaches; a receive-only seat refuses |
  | `{"cmd":"media_stop"}` | `{"event":"media_stop","ok":true,"sent":…}` |
  | `{"cmd":"media_stats"}` | `{"event":"media_stats","attached":…,"data_lane":…,"ended":…,"session":…,"stream":…,"tx":…,"rx":{stream:{"frames","max_gap_ms","lost","heard_ms"}}}`: frames sent and heard, the longest gap between two, seqs lost (late ones not), since the last `media_stats`; `heard_ms` from the last attach to the stream's first frame after it; `ended` why the seat went without a detach (`transport_lost`, `replaced`); with v13.5's mesh, `publishers` (the streams others publish, as the relay told this seat) and `publisher_events` (`{"stream","joined","ms"}` since the last `media_stats`, `ms` from the last attach) |
  | `{"cmd":"media_detach"}` | `{"event":"media_detach","ok":true}` (the frames stop too) |
  | `{"cmd":"carrier","node":P,"to":Q,"timeout_ms":N}` | `{"event":"carrier","ok":…,"ms":…,"links":[…]}`: a bridge through P to Q by PeerId on Amp's carrier protocol, and an Amp link to Q nested in it, held until the client quits; `links` the path kinds to Q (`direct`, `punched`, `carrier`). Relay and store calls to Q then go on it while there is no other |
  | `{"cmd":"store_hold","node":P,"size":B,"salt":S,"hold_s":N,"read":R}` | `{"event":"store_hold","ok":…,"code":…,"reason":…,"blob_id":…,"state":…,"chunk_count":…,"need_count":…,"ms":…}` (pp-specs `contracts/relay/STORE.md`, with pp-cpp-core's client). The lab's blob of `size` bytes: byte k is k mod 251 plus `salt`. `hold_s` 0: until released; `read`: `accounts` (default) or `anyone` |
  | `{"cmd":"store_put","node":P,"size":B,"salt":S}` | `{"event":"store_put","ok":…,"code":…,"reason":…,"complete":…,"need_count":…,"ms":…}` (the chunks the node needs, on `/pp/relay-store/1.0.0`) |
  | `{"cmd":"store_get","node":P,"size":B,"salt":S,"signed":B}` | `{"event":"store_get","ok":…,"code":…,"reason":…,"complete":…,"matches":…,"ms":…}`: every chunk checked against the id, and the bytes against the lab's blob; `signed` false: the unsigned open (a blob anyone may read) |
  | `{"cmd":"store_list","node":P}` | `{"event":"store_list","ok":…,"holds":[{"blob_id","size","state"}],"usage":{…}}` (`usage` as STORE.md's) |
  | `{"cmd":"quit"}` | `{"event":"quit","ok":true}`, then exits 0 |

  An unknown command is answered `{"event":<it>,"ok":false,"error":"unknown command"}`. Flags: `--port N`,
  `--account-seed <64 hex>` (none: a random account), `--seed <multiaddr>` (repeatable: nodes it knows),
  `--udp-receive-buffer-bytes N` (its socket's receive buffer; none: the OS's default, as an app's mesh binds a device
  that serves no one). It prints
  `{"event":"ready","ok":true,"peer_id":…,"account":…,"listen":[…]}` first; its log (stderr) names each command.

  Later, with the scenario that needs them (DESIGN § The lab client): `receipt_revoke` and `clear` (N4).
- **The machinery is pp-cpp-amp's** (`tools/lab` there, at pp-node's pin in `cmake/PpPins.cmake`; the build fetches
  it): `netlab.py` (namespaces, NAT and core routers, netem, conntrack, the scenario), `labnode.py` (drives a JSON-lines
  process), the container (`Dockerfile`) and `nightly_issues.py`. Nothing is copied here. Here: `lab.py` (`PpNode`,
  `LabClient`, `NodeScenario`, the shapes, the scenarios, `VERSIONS`) and `run.sh`. The node needs nothing past the
  base image, so there is no container layer of its own.

`tools/lab/run.sh <bin dir> [--old-node <dir>] [--old-client <pp-node-lab-client>] [--old-seat <pp-node-lab-client>]
[--repeat N] [scenario …]` (needs Docker). `<bin dir>` holds `pp-node`, `pp-node-plus` and `pp-node-lab-client`
(`build/src/app/node`); `BUILD_DIR` says which build fetched Amp's machinery (default `build/`), or `LAB_LIB` points at
it. Logs, the nodes' data folders, each NAT router's conntrack table when a run failed, and `summary.json` go in
`LAB_OUT` (default `./lab-out`). One lab a machine at a time: `run.sh` waits for `/tmp/pp-lab.lock` (`LAB_LOCK` for
another file), as pp-cpp-amp's and pp-cpp-mesh's runners do, holds it until its container is gone, and says whom it
waits for. With `--old-node` (a release's unpacked tarball), `--old-client` or `--old-seat`, each scenario in `VERSIONS`
runs again once per line there, the named processes from the older side (`N1@old-node`, `N1@old-a`, `N3@old-seat-b`, …);
a run whose older side does not exist is not run, and the log says so. The old seat is this commit's client at an older
pp-cpp-mesh tag, a device whose mesh is behind the node's: `tools/lab/build_old_seat.sh <mesh tag> <build dir>` builds
it (the tag cloned into the build folder, every other pin this commit's) and prints its path. The version runs need the
container on the release's base (`LAB_BASE_IMAGE=ubuntu:24.04` off the hosted runner).

| Scenario | Shape | Expect |
|---|---|---|
| N1 | A public `pp-node` (circuit relay on) on the routed internet; devices A and B each behind its own symmetric NAT, on the two edges | B (and A) park on the node. A's direct dial to B (B's router's address, B's LAN address) fails within 10 s. A bridges to B by PeerId only within 5 s; 50 echoes of 1 KiB come back, none lost; B shows the bridge inbound from A. A bridge to a PeerId the node does not know is refused (`target_not_reserved`), not timed out. After both close the node holds no bridge (`pp_circuit_relay_tunnels`), the reservations stay, and a new bridge opens and carries bytes |
| N1-cold | N1's | N1 without A's park: B parks; A associates with the node and nothing keeps its link warm but its circuit requests. Idle 7 s (past Amp's 5 s liveness window), A bridges to B by PeerId only within 5 s; 50 echoes of 1 KiB come back. Idle 7 s again, A bridges to a PeerId the node does not know: `target_not_reserved` (after the node's 6 s far-leg wait), not a closed channel. After A closes the node holds no bridge, B's reservation stays. `summary.json` keeps A's link to the node (`last_rx_age_ms`) before each request and the refusal's `ms` |
| N2 | A public `pp-node-plus` (relay role on), self-certified with owner O; O behind a cone NAT, I (an invitee) behind a symmetric one, S (a stranger) behind another cone NAT | Each `relay_identity` names the relay and O, serves Amp, certifies the PeerId. O registers with a card listing the relay: 200, a receipt of at most 7 days, not past the registration. I and S without an invite: `invite_required`; I with O's invite: 200 and a receipt; I renews: a later receipt. I watches; O sends with I's grant: 200, `mail` within 2 s, I polls the record (sender O, its size) and acks. Restarted with the signing key moved aside: renew `registrar_unavailable` (503), poll still answers, mail kept; key back, restarted: renew 200, both registrations kept. O revokes I's invite: a receipt revoke; I's renew `receipt_revoked`; I still collects; a new send to I is refused (`recipient_not_registered`). `pp_relay_calls_total` moved for each op with its outcome; the node stops in order on `SIGTERM` within 10 s |
| N3 | A public `pp-node` (media relay on); A and B behind symmetric NATs, C and a viewer V behind cone NATs | A quotes the session; A, B, C attach (streams 1, 2, 3, each subscribed to the others'), V receive-only (subscribed to all three); A, B, C send a frame every 20 ms: each hears the others, at least 90 % of what each sent, no gap past 250 ms; V hears all three and sends nothing; four seats in one session. B's link `lossy` (3 % loss, 75 ± 15 ms, both ways) 20 s: at least 90 % of each publisher's frames, both ways. B's router forwards no UDP for 4 s: A and C never stop hearing each other; B's seat holds and hears both again within 5 s of the cut's end; B attaches again (replacing its seat) and hears both within 5 s, they hear it. B cut again for 8 s (`long_cut_8s`, inside Amp's 15 s unanswered-send window): its seat is kept at B and at the node, B hears both again within 5 s, they hear it. V killed: the node lets its seat go within 20 s (a released node before pp-cpp-amp v9.6.0: 55 s; the time in `summary.json`, `v_seat_released_s`). All detached: no seat, no session (`pp_media_relay_participants`, `_sessions`) |
| N3-pub | N3's node; A, B behind symmetric NATs, C and a late seat D behind cone NATs | pp-cpp-mesh v13.5's `publishers`: A, B, C attach (streams 1, 2, 3, each subscribed to the others'); a seat with v13.5's mesh offers it, the node answers it (a node before v13.5: false; an old seat: no field if its mesh is before v13.5, else answered as any seat). Where answered: nobody told of anyone before a frame; B's stream joins at A and C on its first frame (within 2 s), never at B; then A's and C's; D, attaching late, is told 1, 2, 3 at once; B's detach is told as a leave. Where not: nothing told. Every seat hears the others' frames either way. C killed (no detach): the node releases its seat and A and D hear its stream leave within 20 s (Amp's 15 s unanswered-send window, its 2 s grace and a sweep; a released node before pp-cpp-amp v9.6.0: 55 s, the hot link's window; the times in `summary.json`, `vanished_c`); nothing left after |
| NC | A public `pp-node` P (circuit relay on); K, a `pp-node-plus` behind a symmetric NAT without a forward, seeded with P; C behind another symmetric NAT | K's `/status` says it is relayed through P. C reaches K through P: a carrier link (Amp nested in a circuit, whose far leg P opens toward K), on the first try and on a second one. Nothing is lost on the way: it checks the open, not the recovery of a lost OPEN or OPEN_ACK. Each try's answer, with its `ms`, is in `summary.json` |
| P1 | A public `pp-node-plus` started on the Friends preset (`PP_CONFIG`, the file as the release carries it, docs/PRESETS.md) and the space for files a parent gives (`PP_NODE_STORE_MAX_TOTAL_BYTES`), self-certified with owner O; O, I (an invitee), and strangers S and X, each behind a NAT of its own | O registers; I registers with O's invite and its card; S is not let in (`invite_required`). O sends I mail, I polls it; I keeps a file and gets it back, every byte. `/status`: not listed, no DHT and no help, no circuit relay, the media relay on, the store's budget the parent's. I's media quote is taken within 75 s (the node hands its media relay the members' devices each minute); S's is refused (`hop_refused`). S can neither park on the node nor X bridge to it through the node |
| P2 | P1's, on the Friends, for a while preset | As P1 for O and I. O sends I a second mail, then revokes I deleting what it kept: I's poll finds nothing, its get is refused (`not_registered`), the store holds nothing for anyone (`pp_store_holds` 0), and a new send to I is refused |
| P3 | P1's, on the Help the network preset | As P1 for O, I and S's registration. `/status`: listed, the DHT and its help on, the circuit relay on. I's media quote is taken, and so is S's. S parks on the node; X bridges to it through the node and the bridge carries 10 echoes |

Versions (`VERSIONS` in `lab.py`): N1 with the node older, with A older, with A and B older; N1-cold with the node
older, with A older; N2 with the node older (once a release carries `pp-node-plus`), with I older, with O older; N3 with
the node older, with B older, with B an old seat; N3-pub with the node older, with B an old seat; NC with K older, with
P older (C is this commit's: a carrier needs its `carrier` command). The client's runs start with the first release that
has it.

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

- **A seat holds through a short cut, and a vanished one lingered** (N3, 2026-12-11). A seat's channels keep its link
  to the node hot (Amp's 20 s keepalive; the link is dead after 2.5 of them, pp-cpp-amp docs/KEEPALIVE.md): through 8 s
  of nothing neither end gave the seat up and its frames came back alone, and a device that vanished kept its seat on
  the node for that window (about 50 s; 44 s for a viewer on v10.1.0's node), its subscriptions forwarded to it until
  then, and its leave told to the others (`publishers`) only then. An app that sees a gap takes its seat again (the old
  one is replaced at once, not counted twice).
- **A link that sends and hears nothing goes after its unanswered-send window** (2026-12-12). Since pp-cpp-amp v9.6.0
  a link that has sent data and heard nothing back is probed and dropped 2 s later, at whichever end sends. v9.6.0
  probed after the cold window (5 s): a vanished seat went in about 7 s, but a sender lost its seat in a gap over about
  7 s (N3's 8 s cut lost B's seat in every run, `transport_lost` at B at 7.1–7.2 s, with either node). pp-cpp-amp
  v9.7.0 gives the probe its own window, 15 s, the same for every role and at both ends (pp-cpp-mesh v13.8.0's presets;
  an end that let go discards the other's packets without a word, so both must be as patient), tunable
  (`mesh.limits.unanswered_send_window_ms`, `PP_NODE_LIMITS_UNANSWERED_SEND_WINDOW_MS`). Now this build's node lets
  a vanished seat go in 17.0–17.4 s and the others hear it leave in the same poll (N3's viewer 17.0 s, N3-pub's C
  17.3–17.4 s, three runs each); a released node (v10.1.0) still takes 44.0–44.3 s and 50.2 s, the hot link's window:
  the node sends, so its own Amp decides. N3 and
  N3-pub check within 20 s, or 55 s with an older node (`VANISHED_SEAT_OLD_NODE_S`). An 8 s cut is ridden through at
  both ends again, with either node (`long_cut_8s`, a check), and the 4 s cut too.
- **A serving node seats 32 a session** (pp-cpp-mesh's `kMediaRelayServeMaxParticipants`), not a desktop's 8: DESIGN's
  N3 row said "the ninth refused".

- **A Bulk get into a device's default socket stalled** (N9, 2026-12-18). A 3 MiB get from the store through a
  device whose UDP receive buffer is the OS's default (208 KiB on Linux) closed at about 10 s; with an 8 MiB buffer the
  same get took 15 ms, and 16 MiB about 50 ms. Puts were fast either way. pp-cpp-amp sent its whole reliable window at
  once into the small buffer, and each lost packet waited out its own doubling timeout. Fixed on the sending side in
  pp-cpp-amp (a congestion window and fast resends, v9.10.0; pinned with v9.11.0): the same get now takes 14–65 ms, and
  N9 checks it. The client's `--udp-receive-buffer-bytes` sizes a socket for bulk.
- **A node behind a NAT was told it is reached directly** (N9). pp-cpp-mesh's dial-back reached K, a node behind a
  symmetric NAT with no forward, over the link K already had to its seed, so K's verdict was `direct` and it did not
  stay parked. pp-cpp-mesh v14.4.0 dials back from a socket of its own: K is now `relayed` through P
  (`no_router_protocol`), and N9 checks it. The node itself had not parked at all on that rung: it wired none of the
  mesh's reach (fixed with this scenario, projects/home-node hn5 step 1). Released nodes before these pins (11.1.0
  and older) are told `direct` behind such a NAT.

N1 passes with v10.1.0's `pp-node` too (its release reads the PIN as `PP_BROWSER_PIN`; the lab sets the name each
release reads), and so does N3. Next (projects/node-lab PHASES): pp-cpp-mesh v13.5.0's `publishers` across versions,
the rest of N3 and N5 (a), to retire `docker-compose.hard-lab.yml`.
