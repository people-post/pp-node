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

**Open, with defaults until decided:**

- The client as a tool of its own rather than a probe mode (NL006): default, its own tool.
- The gate on release candidates only, after two informational weeks (NL007): default, as written.
- The compose labs' call phases going to pp-cpp-comms' lab (NL008): default, as written; each goes on comms' list of
  next scenarios before its compose file is deleted.
- Older clients before the first release with the lab client: default, none (cover starts then), rather than an
  adapter for the probe.
- N6's rebinding: `lab.py` drops the router's mappings (`conntrack -F`) and renumbers its WAN address itself; if
  Amp's lab grows a helper for its own rebinding scenario (its A2), the lab uses that instead.

**Next:** phase 1, the client.
