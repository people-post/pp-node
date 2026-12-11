# The node lab — current state

**As of:** 2026-12-11

Design written ([DESIGN.md](DESIGN.md)); NL001–NL005 accepted by Hongwei on 2026-12-11 (a lab of its own on Amp's
machinery, the real binary with a thin client, scenarios judged from outside with N1 and N2 first, versions meeting,
the compose labs retiring); NL006–NL009 proposed. Nothing built.

- **The machinery is there:** pp-node pins pp-cpp-amp v9.3.0, whose `tools/lab` has `netlab.py`, `labnode.py`, the
  container and `nightly_issues.py`, and the build fetches it. Nothing is needed from pp-cpp-amp for the first cut.
- **Versions:** v10.1.0 is the one release (`pp-node` only, its tarball on its GitHub release): N1's `node old` run can
  start with the first cut. No release has `pp-node-plus` or the lab client yet.
- **The compose labs** stay as they are, driven by the app's lab driver, until phases 6–8;
  [`packaging/pp-node/HARD_LAB.md`](../../packaging/pp-node/HARD_LAB.md) is now a pointer here.

**Settled (Hongwei, 2026-12-11):** NL006–NL009 accepted as written (the client its own tool; the gate a release
candidate's after two informational weeks; the compose labs' call phases go to the library that owns them, each on
that lab's list before its compose file is deleted; the node read from outside). Older clients before the first
release with the lab client: none (cover starts then), not an adapter for the probe. N6's rebinding: `lab.py` drops
the router's mappings (`conntrack -F`) and renumbers its WAN address itself; if Amp's lab grows a helper for its own
rebinding scenario (its A2), the lab uses that instead.

**Next:** phase 1, the client.
