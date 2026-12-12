# The node lab — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [DESIGN.md](DESIGN.md).

## The first cut

- [x] **1. The client** (NL002, NL006): `pp-node-lab-client` in `src/app/tools/lab-client/`, with the probe's Amp
      pieces moved to a source both link; the commands N1 and N2 need (links, `park`, the bridge commands, the relay
      role's commands, `snapshot`); the echo protocol. The probe and the relay-smoke scripts unchanged.
- [x] **2. The machinery here** (NL001): `tools/lab/lab.py` (`PpNode`, `LabClient`, `NodeScenario`, the public-node
      and behind-a-NAT shapes), `tools/lab/run.sh` on Amp's `tools/lab` at the pin, `tools/lab/README.md`.
- [ ] **3. N1 and N2** (NL003): circuit relay through symmetric NATs; the relay role's register → receipt → mailbox,
      with `registrar_unavailable` and the revoke. Three passing runs each on a workstation and by hand on the hosted
      runner. *Built; five passing runs each on a workstation (2026-12-11); the hosted runner's by hand is left.*
- [x] **4. Versions** (NL004): `--old-node` (a release's tarball) and `--old-client` (a client built at a release tag);
      N1 against v10.1.0's `pp-node`. The rest wait for their older side: a release with the client, a release with
      `pp-node-plus`.
- [ ] **5. The nightly** (NL001, NL007): `.github/workflows/lab-nightly.yml`, every scenario three times, the version
      runs, an issue per failing scenario. Informational for two weeks; then the gate goes into
      [docs/RELEASE.md](../../docs/RELEASE.md) (read the lab before a release candidate). *The workflow is written;
      its first runs on `main`, the two weeks and the gate are left.*

## Retiring the compose labs (NL005, NL008)

Each step: the scenarios pass here (or the owning lab has them on its list), the app's lab driver drops the suite,
then the compose file and what only it used are deleted here and [docs/TESTING.md](../../docs/TESTING.md) points its
rows at the lab.

- [ ] **6. N3 and N5 (a); retire `docker-compose.hard-lab.yml`.** Media relay (seats, forwarding, `lossy` and
      `narrow` links, a cut and a reattach, a receive-only seat, the seat limit) and a stale address. The chat during
      a call goes on pp-cpp-comms' lab's list. The app's driver drops `--suite hard`, `hard-w2` and `hard-w3`.
  - [x] **6a. N3's seats:** the client's media commands (`media_quote`, `media_attach`, `media_subscribe`,
        `media_send`, `media_stop`, `media_stats`, `media_detach`); N3 on the public node with seats behind symmetric
        and cone NATs: forwarding (counts, gaps), a receive-only seat, B `lossy`, B cut and its seat taken again, a
        vanished seat let go (within 20 s with pp-cpp-amp v9.7.0; 55 s on a node before v9.6.0), an 8 s cut
        ridden through at both ends, nothing left when the seats leave. N3 with v10.1.0's `pp-node` too.
  - [x] **6b. The old seat** (NL004): `--old-seat`, this commit's client at an older pp-cpp-mesh tag
        (`tools/lab/build_old_seat.sh`); `N3@old-seat-b`.
  - [x] **6c. pp-cpp-mesh v13.5.0's `publishers` across versions** ([DESIGN § Versions meet](DESIGN.md#versions-meet-nl004)):
        the pin, the client's `publishers` (where its mesh has them), and the three checks as N3-pub: (a) a released
        node with new seats, (b) a v13.4.0 seat and a v13.5.0 seat in one session on the new node, (c) the op itself.
  - [ ] **6d. The rest of N3:** the data track's repairs under `lossy`, `narrow`, the seat limit (32 on a serving
        node), a session moved to a second node; then N5 (a) and the retirement.
- [ ] **7. Retire `docker-compose.hard-lab-cgnat.yml`.** Its node rows are N1 and N3 (with N3's second node for the
      session move); COLD-AWAIT, FLIP, PRIVATE, GROUP-MOVE's choice and BROADCAST go on pp-cpp-comms' lab's list (STACK
      and COLD-DIRTY are its C2, UPGRADE the mesh's L4 and L5 and comms' C3). The app's driver drops `--suite hard-w5`;
      `Dockerfile.hard-gw` and `hard-gw-entrypoint.sh` go with it.
- [ ] **8. N5 (b); retire `docker-compose.dht-lab.yml`.** The DHT among a seed and 12 nodes; the call to an address
      found in the DHT goes to the app's lab. The app's driver drops `--suite dht`; `Dockerfile.hard-peer`, the
      probe's hard-lab modes and `packaging/pp-node/HARD_LAB.md` (a pointer since this project) go with it.

`docker-compose.relay-smoke.yml` stays: it checks the packaged image, not network behaviour.

## The rest

- [ ] **9. N4**: limits, budgets and admission.
- [ ] **10. N6**: a restart under load (`SIGTERM`, `SIGKILL`) and the home node's rebinding.
- [ ] **11. N7**: the ledger role, behind `--with-ledger`.
- [ ] **Later:** N8 (egress, when pp-specs NS015's service is built); a circuit through two nodes (when the mesh has
      one); N1 under `lossy` and `narrow`; the directory in N5.
