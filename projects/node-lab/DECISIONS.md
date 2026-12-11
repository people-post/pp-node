# The node lab — decisions

Rationale for [DESIGN.md](DESIGN.md). An entry is **Accepted** where Hongwei agreed it, **Proposed** where it waits.
Outcomes move to `docs/` and `tools/lab/README.md` when they ship; mark the entry **superseded by** that doc then.

## NL001 — pp-node has its own lab, on Amp's machinery

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-11)  
**Decision:** pp-node keeps a lab in `tools/lab`, as pp-cpp-amp, pp-cpp-mesh and pp-cpp-comms do, on pp-cpp-amp's
`tools/lab` machinery: `netlab.py` (namespaces, cone and symmetric NAT routers, core routers, `tc netem`, conntrack,
the runner with `--repeat`), `labnode.py` (drives a JSON-lines process), its `Dockerfile` and `run.sh` (one privileged
container) and `nightly_issues.py` (an issue per failing scenario, closed when it passes again). The lab takes them
from the copy of pp-cpp-amp the build fetches anyway, at pp-node's pin (`cmake/PpPins.cmake`;
`build/_deps/pp_cpp_amp-src/tools/lab`), or from `LAB_LIB`, exactly as the mesh's and comms' `run.sh` do; it copies
none of it. Here: `lab.py` (the node and client classes, the shapes, the scenarios, the version runs), `run.sh` and
`README.md`. It runs every night on `main` on a GitHub-hosted `ubuntu-24.04` runner, never on pull requests (by hand,
`workflow_dispatch` or `run.sh`, for a change to a service the lab covers), and it is soft-required before a tag: a red
lab before a tag is read, and the tag says why it went anyway.  
**Why:** every library under the node checks its own layer on real shapes; the node, the part an operator actually
runs, had only compose labs that an app's driver ran, mixed with call phases.

## NL002 — The real binary is tested; a thin JSON-lines client drives it

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-11)  
**Decision:** the server side of every scenario is the `pp-node` or `pp-node-plus` binary a release ships, built from
this commit (or a released one, NL004), started as an operator starts it: its environment (`PP_NODE_*`), its data
folder, `pp-node operator` for the relay's certificate. There is no lab build of the node and no lab-only server. The
lab reads the node from outside: its status HTTP (`/status`, `/metrics`), its log and its data folder. The devices are
`pp-node-lab-client`, one process per device: an Amp stack on a real UDP socket with the clients a device uses (the
mesh's circuit and media relay clients; the relay calls signed with pp-cpp-core's builders), commands on stdin and
answers on stdout, one JSON object per line, as the other labs' nodes.  
**Why:** an operator runs the binary, not its libraries; a bug in its config, its start order or its limits is only
seen there. A thin client keeps the judgement on what the node gives a device, not on a product's logic.

## NL003 — Scenarios are what a node does for others, judged from outside

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-11)  
**Decision:** a scenario is a service the node gives devices, asserted on what the devices get (a bridge and its
bytes, frames and their gaps, the relay calls' answers and codes) and on what the node reports (`/status`, `/metrics`).
The catalogue: circuit relay (two devices behind symmetric NATs reach each other only through the node); media relay
(seats, forwarding, loss and reattach under netem); the relay role over Amp (register, invite, provider receipts —
issue, renew, revoke, `registrar_unavailable` —, the mailbox's send, poll and watch, budgets and limits); discovery
(seeds, the DHT, a stale address); lifecycle (a restart under load, the node's own NAT rebinding); the ledger role
(optional, behind its flag); later, egress for a VPN (pp-specs NS015). The first cut is N1, circuit relay through
symmetric NATs, and N2, the relay role's register → receipt → mailbox ([DESIGN § The scenarios](DESIGN.md#the-scenarios)).  
**Why:** the node is a server for others; what matters is what they get from it, on the networks they have.

## NL004 — Versions meet in the lab

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-11)  
**Decision:** a scenario marked for versions runs again with some of its processes from a released version, each way
round:
- **A released node with this commit's clients** (`--old-node`): the binaries a GitHub release of pp-node carries,
  from its tarball (`pp-node-X.Y.Z-linux-amd64.tar.gz`, and `pp-node-plus-…` once a release has one), unpacked and
  mounted as they are: no rebuild, so the lab runs exactly what operators run. The nightly takes the newest release
  (`vX.Y.Z`, not a candidate) whose commit is not this one; today that is v10.1.0.
- **This commit's node with released clients** (`--old-client`): `pp-node-lab-client` built from the newest release
  tag that has it, in a worktree at that tag with that tag's pins, so the client carries the mesh's and pp-cpp-core's
  client code of that release (pp-node's pins follow the app's version set). Cover starts at the first release with
  the client.

The JSON lines are the lab's contract: a command or a field is added, never renamed or removed, so every released
client answers every newer lab.  
**Why:** a node must serve the devices already out there, and devices must keep working with nodes that are not
upgraded; checked by hand once, it is not checked again.

## NL005 — The compose labs retire into this one; relay-smoke stays

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-11)  
**Decision:** `packaging/pp-node/docker-compose.hard-lab.yml`, `docker-compose.hard-lab-cgnat.yml` and
`docker-compose.dht-lab.yml`, with `HARD_LAB.md` (written when a browser app drove them), retire by moving each of
their scenarios ([DESIGN § What the compose labs become](DESIGN.md#what-the-compose-labs-become)). Each file goes in its
own phase, once its scenarios pass here and the app's lab driver no longer runs it; until then `HARD_LAB.md` is a
pointer to this project. `docker-compose.relay-smoke.yml` stays: it checks the packaged image from the host (L0–L2,
`IMAGE_SMOKE.md`), not network behaviour.  
**Why:** one lab per layer, on one machinery; a compose lab driven from another repository's scripts drifts from the
node it tests.

## NL006 — The client is a new tool beside the probe, sharing its Amp pieces

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-11)  
**Decision:** `pp-node-lab-client` (`src/app/tools/lab-client/`, built with the other lab tools into
`build/src/app/node/`) is a long-lived JSON-lines process. It does not grow out of `pp-node-probe` as another mode: the
probe is one run per mode, with flags, and the relay-smoke scripts depend on it as it is. The pieces both need (the
Amp stack on a socket, pumping, the circuit bridge's target side, the media relay attach) move into a small source
both link (`src/app/tools/common/`). The probe's hard-lab modes (`bridge-target`, `bridge-via-hop`,
`direct-expect-fail`, `media-recv`, `media-send`) go with the last compose lab.  
**Why:** the lab's contract is a conversation (park, then bridge, then echo, then close), which a one-shot mode
cannot hold; keeping the probe as it is keeps the image smokes working through the move.

## NL007 — The gate is a release candidate's; informational for two weeks first

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-11)  
**Decision:** "soft-required before a tag" (NL001) means before a release candidate, `vX.Y.Z-rc.<n>` (a release
promotes a candidate, so it is covered). Library tags (`lib-vX.Y.Z`) are not gated: they publish nothing that runs,
and the app's lab covers what it links. The nightly is informational for its first two weeks on `main`; then
`docs/RELEASE.md` gets the gate.  
**Why:** the lab tests binaries; the first runs on a hosted runner need reading before they can hold anything.

## NL008 — The compose labs' call phases go to the library that owns them

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-11)  
**Decision:** of the compose labs' scenarios, this lab takes what the node does (a bridge, a seat, a record, a
lookup). A call's behaviour on a path (cold, dirty book, upgrade, flip, a stranger's call, a group's moves, a
broadcast) is pp-cpp-comms' lab's; a link's reach and punch are pp-cpp-mesh's; what needs a product (its GUI, its
devices) stays in the app's lab. Where the owning lab does not yet have a phase, it goes on that lab's list of next
scenarios before the compose file is deleted, so nothing is dropped unseen.  
**Why:** each library already checks its own layer (comms CL003, the mesh's lab); the hard lab predates that split.

## NL009 — The node is read from outside; a lab switch only where nothing else shows it

**Date:** 2026-12-11  
**Status:** Accepted (Hongwei, 2026-12-11)  
**Decision:** the lab reads the node through what an operator has: `/status`, `/metrics`, the log, the data folder.
A lab-only switch in the binary (as `PP_NODE_LAB_DHT_FIND` for `/dht/find`) is added only where nothing an operator
sees shows the behaviour, and it is off unless set.  
**Why:** a lab that needs hooks tests the hooks; the switches it does need stay few and visible.
