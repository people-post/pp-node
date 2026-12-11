# The node lab — current state

**As of:** 2026-12-11

NL001–NL009 accepted (Hongwei, 2026-12-11). The first cut is built ([PHASES.md](PHASES.md) 1, 2 and 4; 3 and 5 wait
for the hosted runner); how to run it: [tools/lab/README.md](../../tools/lab/README.md).

- **The client:** `pp-node-lab-client` (`src/app/tools/lab-client/`), built with the binaries when pp-node is the
  top-level project (`PP_NODE_BUILD_LAB`, off when another project adds it). The commands N1 and N2 need; the media
  commands (N3), `receipt_revoke` and `clear` (N4) come with their scenarios. The probe's Amp pieces are in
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

**Next:** a run of N1 and N2 by hand on the hosted runner (`workflow_dispatch`), then phase 6 (N3 and N5 (a)).
