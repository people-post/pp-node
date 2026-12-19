# The node lab — current state

**As of:** 2026-12-18

NL001–NL009 accepted (Hongwei, 2026-12-11). The first cut is built ([PHASES.md](PHASES.md) 1, 2 and 4; 3 and 5 wait
for the hosted runner), N3's seats and the old seat, and pp-cpp-mesh v13.5.0's `publishers` across versions (6a–6c);
how to run it:
[tools/lab/README.md](../../tools/lab/README.md).

- **The client:** `pp-node-lab-client` (`src/app/tools/lab-client/`), built with the binaries when pp-node is the
  top-level project (`PP_NODE_BUILD_LAB`, off when another project adds it). The commands N1, N2 and N3 need (N3's:
  `media_quote`, `media_attach`, `media_subscribe`, `media_send`, `media_stop`, `media_stats`, `media_detach`; with
  v13.5's mesh, `publishers` in the quote's and attach's answers and who publishes in `media_stats`); `receipt_revoke`
  and `clear` (N4) come with their scenario. The probe's Amp pieces are in
  `src/app/tools/common/`, which both link; the probe is otherwise as it was.
- **The machinery:** `tools/lab/run.sh` takes pp-cpp-amp's `tools/lab` at the pin (v9.4.0) from the build's fetched copy;
  nothing copied, nothing needed from pp-cpp-amp.
- **N1 and N2** pass on a workstation, five runs each (`--repeat 5`), in about 18 s and 6 s a run. N1 with v10.1.0's
  `pp-node` passes three runs of three (`--old-node`); the other version runs wait for a release with the client, and
  N2's node run for a release with `pp-node-plus`.
- **N1-cold** (N1 without A's park, on pp-cpp-amp v9.4.0 and pp-cpp-mesh v13.4.0) passes five runs of five, and five
  of five with v10.1.0's `pp-node` (a new device, an older node); its refusal of an unknown PeerId arrives at about
  6.0 s. The build before those pins fails it three runs of three: the channel closes at 5.0 s (`closed`).
- **N9** (the store, projects/store step 8; 2026-12-19) passes three runs of three, about 25 s a run, on
  pp-cpp-amp v9.11.0 and pp-cpp-mesh v14.4.0. It found three things, all fixed and now checked: a Bulk get into the
  OS's default socket stalled (pp-cpp-amp v9.10.0), the mesh's dial-back told a node behind a NAT it was direct
  (pp-cpp-mesh v14.4.0), and the node never wired the mesh's reach for its relayed rung (projects/home-node hn5
  step 1). The client's store commands:
  `carrier`, `store_hold`, `store_put`, `store_get`, `store_list`; `--udp-receive-buffer-bytes` sizes its socket.
- **The nightly** (`.github/workflows/lab-nightly.yml`, 09:53 UTC) is written, not yet run on the hosted runner:
  informational for two weeks from its first run on `main` (NL007), then the gate goes into `docs/RELEASE.md`.
- **What it found** (tools/lab/README.md § What it found): a device whose link to the node was cold lost it at Amp's
  5 s liveness window before the node's refusal of an unknown PeerId arrived (its 6 s far-leg wait): fixed in
  pp-cpp-mesh v13.4.0 (a circuit request holds the link warm until answered), checked by N1-cold; a park is a lease the
  device renews; a revoked invitee stays counted in `pp_relay_registrations` (DESIGN's N2 row now says so).

- **N3** (the media relay's seats, on pp-cpp-mesh v13.4.0) passes five runs of five, about 60 s a run: in a clean
  5 s window each seat hears every frame the others sent (250 of 250), the longest gap 21 ms; with B `lossy` 20 s,
  94.5–97.9 % of each publisher's frames arrive both ways; through B's 8 s cut A and C hear each other without a gap
  past 21 ms, B's seat holds and its frames come back, and B's new seat hears both 20–70 ms after attaching; V's seat
  (its process killed) is let go at 50.2 s; about 24,000 frames forwarded a run, none dropped. With v10.1.0's `pp-node`
  (`N3@old-node`) it passes three of three (and N3 three of three beside it): the same counts; V's seat let go at
  44.1 s. `N3@old-b` waits for a release with the client.
- **On pp-cpp-mesh v13.5.0** (the pin since this branch) every N3 run passes again, five of five each: `N3` (lossy
  95.7–97.5 %, the longest clean and through-the-cut gap 21 ms, V let go at 50.1–50.2 s, B's new seat hearing both
  22–54 ms after attaching, about 23,900 frames forwarded a run, none dropped), `N3@old-node` (v10.1.0's `pp-node`:
  95.2–97.5 %, V let go at 44.1 s, about 21,250 forwarded) and `N3@old-seat-b` (B a v13.4.0 seat: 95.4–97.4 %, the same
  gaps).
- **The old seat** (`--old-seat`, `tools/lab/build_old_seat.sh`): this commit's client at an older pp-cpp-mesh tag.
  Shown first with v13.3.0 on the v13.4.0 pin (`N3@old-seat-b` three of three), then with v13.4.0 on v13.5.0's.
- **`publishers` across versions** (N3-pub, five runs of five each, about 8 s a run before the vanished seat, about 59 s
  since): **(a)** `N3-pub@old-node` (v10.1.0's `pp-node`, seats at v13.5.0): every quote answers `publishers` false,
  nothing is ever told, every seat hears the others (150 of 150 frames in 3 s), and `N3@old-node` passes as above;
  **(b)** `N3-pub@old-seat-b` (the node at v13.5.0, B at v13.4.0): B's answers carry no `publishers`; A and C hear B's
  stream join in the same millisecond as its first frame (about 1.05–1.15 s after their attach), never their own; B
  keeps every frame it subscribed to (150 of 150 from A and from C); D, late, is told 1, 2, 3 at its attach (3 ms), and
  B's detach as a leave (about 50 ms); **(c)** `N3-pub`: the same with B new, which is told A's and C's streams and
  never its own.
- **A vanished seat** (N3-pub, three runs of three each way): C killed, no detach. The node releases its seat at
  50.0–50.5 s and A and D hear its stream leave in the same poll (50.0–50.5 s); on v10.1.0's node the seat is released
  at 50.3 s (nothing is told there). N3's viewer, which never sent, is let go at 50.1–50.2 s (44.1 s on v10.1.0). The
  check is "within 55 s": it pins today's window, a hot link's dead-peer window (2.5 × Amp's 20 s hot keepalive);
  pp-cpp-mesh's owner plans liveness from traffic flowing (an Amp change), and the times kept in `summary.json`
  (`vanished_c`, `v_seat_released_s`) will show the shrink.
- **Found on pp-cpp-amp v9.6.0** (2026-12-12): a link that sent and heard nothing back was probed after Amp's 5 s cold
  window and dropped 2 s later. A vanished seat went in 7.1–7.4 s, but a sender lost its seat in a gap over about 7 s:
  N3's 8 s cut lost B's seat in every run, with either node (B's own Amp let it go, `transport_lost`, at 7.1–7.2 s).
- **Resolved by the unanswered-send window** (pp-cpp-amp v9.7.0, pp-cpp-mesh-types v2.4.0, pp-cpp-mesh v13.8.0;
  Hongwei, 2026-12-12): a link is probed after its sends go unanswered for 15 s, the same for every role and at both
  ends, tunable (pp-node: `mesh.limits.unanswered_send_window_ms`, `PP_NODE_LIMITS_UNANSWERED_SEND_WINDOW_MS`;
  docs/CONFIGURATION.md). Three runs of each:
  this build's node lets N3's viewer go at 17.0 s and N3-pub's C at 17.3–17.4 s (A and D hear its leave in the same
  poll); v10.1.0's node at 44.0–44.3 s and 50.2 s. The checks are within 20 s, or 55 s with a node before v9.6.0.
  N3's 8 s cut (`long_cut_8s`) is a check again: B's seat kept at B and at the node, B hears A and C again and they
  hear B, on this build's node and on v10.1.0's (`N3@old-node`), where the device's 15 s decides. The 4 s cut stays.
  `N3`, `N3@old-node`, `N3-pub` and `N3-pub@old-node` pass three of three: about 61 s a run (88 s with the older
  node), N3-pub about 26 s (58 s).
- **Found with N3** (tools/lab/README.md § What it found): a seat's link is hot, so a seat holds through a cut shorter
  than Amp's window (2.5 × the 20 s hot keepalive) and a vanished device's seat stays that long; a serving node seats
  32 a session, not a desktop's 8 (DESIGN's N3 row corrected). In pp-node itself: `-DPP_CPP_MESH_GIT_TAG=…` (any
  `-D<PREFIX>_GIT_TAG`) on a fresh build folder gave way to the pin at the first configure; since pp-node took
  pp-cpp-common's `cmake/PpFetchPin.cmake` (cpp-source-layout CS016) a `-D` tag wins on the first configure too.
  `build_old_seat.sh` keeps `-DPP_CPP_MESH_SOURCE_DIR`.

- **The nightly** builds the old seat too, at the mesh pin before the last move (v13.4.0 now; `old_seat_mesh` names
  another), so `N3@old-seat-b` and `N3-pub@old-seat-b` run every night; written, not yet run on the hosted runner.

**Next:** a run of N1, N2, N3 and N3-pub by hand on the hosted runner (`workflow_dispatch`); the rest of N3 (6d) and
N5 (a).
