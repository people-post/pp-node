# The node lab

What a node does for others, on real sockets, real NATs and real time, and between this build and released ones: the
real `pp-node` and `pp-node-plus` binaries in network namespaces, a thin client that uses them as a device would, and
a nightly run that opens an issue per failing scenario. It runs on pp-cpp-amp's lab machinery, as pp-cpp-mesh's and
pp-cpp-comms' labs do.

## Why

- **What the tests cannot show.** The in-process tests hold the services' logic (the relay role's calls, the mailbox,
  the circuit and media relays on loopback harnesses). They do not show the binary an operator runs: its config, its
  data folder, its restarts, its limits, and what a device behind a NAT gets from it.
- **One lab for the node, not three compose files.** The compose labs in `packaging/pp-node/` (the hard lab, its
  CGNAT shape, the DHT lab) were built when a browser app drove them, and most of their phases check calls, which are
  pp-cpp-comms' now. Each library checks its own layer on Amp's machinery; the node's scenarios belong here, and each
  compose lab retires once its scenarios have moved ([PHASES.md](PHASES.md)).
- **Versions meet.** A node serves devices of every app version still in use, and devices meet nodes of every
  release still running. The lab runs a scenario with the node from this commit and released clients, and with a
  released node and the clients from this commit.

Start with [DESIGN.md](DESIGN.md); decisions in [DECISIONS.md](DECISIONS.md) (NL001–NL009); order of work in
[PHASES.md](PHASES.md); status in [CURRENT_STATE.md](CURRENT_STATE.md). Where the lab sits among the test tiers:
[docs/TESTING.md](../../docs/TESTING.md#the-node-lab).
