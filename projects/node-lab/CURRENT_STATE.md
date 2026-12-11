# The node lab — current state

**As of:** 2026-12-11

NL001–NL009 accepted (Hongwei, 2026-12-11). The first cut is built ([PHASES.md](PHASES.md) 1, 2 and 4; 3 and 5 wait
for the hosted runner), and N3's seats and the old seat (6a, 6b); how to run it:
[tools/lab/README.md](../../tools/lab/README.md).

- **The client:** `pp-node-lab-client` (`src/app/tools/lab-client/`), built with the binaries when pp-node is the
  top-level project (`PP_NODE_BUILD_LAB`, off when another project adds it). The commands N1, N2 and N3 need (N3's:
  `media_quote`, `media_attach`, `media_subscribe`, `media_send`, `media_stop`, `media_stats`, `media_detach`);
  `receipt_revoke` and `clear` (N4) come with their scenario. The probe's Amp pieces are in
  `src/app/tools/common/`, which both link; the probe is otherwise as it was.
- **The machinery:** `tools/lab/run.sh` takes pp-cpp-amp's `tools/lab` at the pin (v9.4.0) from the build's fetched copy;
  nothing copied, nothing needed from pp-cpp-amp.
- **N1 and N2** pass on a workstation, five runs each (`--repeat 5`), in about 18 s and 6 s a run. N1 with v10.1.0's
  `pp-node` passes three runs of three (`--old-node`); the other version runs wait for a release with the client, and
  N2's node run for a release with `pp-node-plus`.
- **N1-cold** (N1 without A's park, on pp-cpp-amp v9.4.0 and pp-cpp-mesh v13.4.0) passes five runs of five, and five
  of five with v10.1.0's `pp-node` (a new device, an older node); its refusal of an unknown PeerId arrives at about
  6.0 s. The build before those pins fails it three runs of three: the channel closes at 5.0 s (`closed`).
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
- **The old seat** (`--old-seat`, `tools/lab/build_old_seat.sh`): this commit's client at an older pp-cpp-mesh tag.
  Shown with v13.3.0: `N3@old-seat-b` passes three runs of three (B the old seat), with the counts of N3.
- **Found with N3** (tools/lab/README.md § What it found): a seat's link is hot, so a seat holds through a cut shorter
  than Amp's window (2.5 × the 20 s hot keepalive) and a vanished device's seat stays that long; a serving node seats
  32 a session, not a desktop's 8 (DESIGN's N3 row corrected). In pp-node itself: `-DPP_CPP_MESH_GIT_TAG=…` (any
  `-D<PREFIX>_GIT_TAG`) on a fresh build folder gives way to the pin at the first configure (`cmake/PpFetchPin.cmake`
  adopts the pin when it has no last pin recorded), though `cmake/PpPins.cmake` says it overrides a build's tag; a
  second configure keeps it. `build_old_seat.sh` uses `-DPP_CPP_MESH_SOURCE_DIR` instead.

**Next:** pp-cpp-mesh v13.5.0's `publishers` across versions (PHASES 6c); a run of N1, N2 and N3 by hand on the hosted
runner (`workflow_dispatch`); the rest of N3 (6d) and N5 (a).
