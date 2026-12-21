# Testing pp-node

<!-- Moved here with pp-node, 2026-11-28; earlier history is in the repository pp-node came from. -->

The node's test purposes. The tiers and layers, and the app's purposes (`B-*`), are the app's. Every test here runs
in CI (`ctest`); the smokes are this repo's `scripts/test/pp_node_*`, run by the lab driver of the app that pins this
repo (`--suite …` below), which builds or finds this repo at its pin (`PP_NODE_ROOT` for a checkout). The hard-lab
and mix smokes below (force, link, discovery, NAT, mix) are the app's too, beside its driver. The hard lab's app-side
rows (`B-HARD-*`) stay listed here with the lab they share. The node lab is this repo's own: [§ The node lab](#the-node-lab); run it with `tools/lab/run.sh build/src/app/node`
([tools/lab/README.md](../tools/lab/README.md)). How much one node serves under load: [STRESS_LAB.md](STRESS_LAB.md).

CI also runs every test here under AddressSanitizer, LeakSanitizer and UBSan (the `sanitize` job, Debug, Linux; the
libraries pinned are built instrumented, their tests are not run). Locally, the same:

```bash
flags="-fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer"
cmake -S . -B build-asan -G Ninja -DCMAKE_BUILD_TYPE=Debug -DCMAKE_C_FLAGS="$flags" -DCMAKE_CXX_FLAGS="$flags" \
  -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=address,undefined" -DCMAKE_SHARED_LINKER_FLAGS="-fsanitize=address,undefined"
cmake --build build-asan && ASAN_OPTIONS=detect_leaks=1 ctest --test-dir build-asan --output-on-failure
```

## The node lab

A tier of its own between the smokes and the app's lab ([projects/node-lab](../projects/node-lab/), NL001–NL009):

| Tier | What it runs | What it shows | Cadence |
|------|--------------|---------------|---------|
| In-process tests (`ctest`) | The services' libraries on loopback harnesses and fakes | The protocol, the stores, the limits' logic, pp-specs' vectors | Every PR |
| Smokes (`scripts/test/pp_node_*`, the app's driver) | The packaged image or binary, probes on the host | It starts with its caps; capacity curves, soak, chaos (`N-SMOKE` … `N-MIX`) | Release (L0) and on demand |
| **The node lab** (`tools/lab`) | The real `pp-node` / `pp-node-plus` in network namespaces behind cone and symmetric NATs, `tc netem`, a thin client per device, released versions | What a node does for others on real sockets, NATs and time, and between versions | Nightly on `main`; soft-required before a release candidate |
| The app's lab | The app's product stacks | What needs a product (its GUI, push, devices) | The app's |

Its scenarios and the purposes they carry:

| Scenario | Purposes |
|----------|----------|
| N1 Circuit relay through NATs | N-HARD-FORCE (circuit half), N-HARD-SEED-ONLY, N-HARD-CGNAT-ISH, N-VERSIONS |
| N2 The relay role: register → receipt → mailbox | N-RELAY-ROLE, N-VERSIONS |
| N3 Media relay | N-HARD-FORCE (media half), N-HARD-LOSSY, N-HARD-BW, N-VERSIONS |
| N4 Limits, budgets, admission | N-ADMIT-HARD, N-RELAY-ROLE |
| N5 Discovery | N-HARD-STALE-ADDR, N-HARD-DHT |
| N6 Lifecycle | N-CHAOS's restart on real networks |
| N7 The ledger role | N-LEDGER on real sockets |

## Purpose catalog — pp-node (`N-*`)

| ID | Purpose | Topology | Pass / fail (qualify) | Cadence |
|----|---------|----------|------------------------|---------|
| **N-SMOKE** | Packaged node boots with expected caps | 1 container/binary | `/healthz` + `/status`; caps match env | Release + PR optional |
| **N-REACH** | External peer can use hop | Probe host ≠ hop netns | Media `RequestQuote` + circuit bridge payload | Local dogfood; release optional |
| **N-FANOUT** | Real multi-process fan-out | hop + client-a + client-b | Attach×2, subscribe, ≥1 frame each receiver; no peer mix | Nightly / release-optional |
| **N-ADMIT** | Admission under deploy profile | hop + stranger probe | Expected reject/accept; status counters move | Nightly |
| **N-CAP-MEDIA** | Media hop capacity | 1 hop + N attachers | Success ≥ X% to N₀; graceful degrade; no crash; RSS/FD bounded | Nightly / manual |
| **N-CAP-CIRCUIT** | Circuit bridge capacity | 1 hop + M bridges | Setup ≥ Y%; teardown reclaims capacity | Nightly / manual |
| **N-SOAK** | Long-run stability | hop + churning clients | T hours: 0 fatal; FD/RSS bounded; dials still accepted | Weekly / pre-release |
| **N-CHAOS** | Process/network faults | kill/pause/restart | Survivors recover or fail cleanly; hop accepts new work | Manual / weekly |
| **N-MIX** | Hop interference (existing smokes in parallel) | 1 hop + allowlisted children | Each child keeps its own criteria; hop `/healthz` after | Nightly |
| **N-LEDGER** | pp-node runs a pp-ledger role on its mesh (pp-ledger platform-integration pi4) | Standalone beacon → pp-node relay → miner; beacon → relay → pp-node miner (local processes; pp-ledger's smoke library) | The tip advances after a transaction inject; the pp-node role serves `pp-client` on the node's address; it runs on the node's runtime | Before a ledger pin bump; manual |
| **N-RELAY-PAY** | A friend pays the owner's relay on a real ledger (relay payment, first loop fl4) | A local pp-ledger network (pp-ledger's smoke library, finality 3600 s) + one pp-node relay + two lab accounts | An owner's priced offer; `payment_required`; a quote; the transfer seen before it is final admits the friend until an hour past its finality; counted once final; `register` taken until the paid time; `/metrics` and `operator payments` show it | Before a ledger pin bump; manual (about an hour: the ledger's shortest finality is 1 h) |
| **N-HARD-FORCE** | Forced hop: no A↔B route | A \| hop \| B isolated nets | Circuit + media via hop; direct fails | Nightly (when scaffolded) |
| **N-HARD-LOSSY** | Forced hop + link impairment | Wave 1 + netem | Wave 1 still completes; no hop fatal | Nightly / weekly |
| **N-HARD-ASYM** | Asymmetric / outbound-only path | Wave 1 + asym profile | Completes via circuit/dial-back story | Nightly / weekly |
| **N-HARD-STALE-ADDR** | Unusable advertised listen | Forced topo + bad advertise | Hop/book path succeeds; stale direct fails | Nightly |
| **N-HARD-SEED-ONLY** | PeerId + seed/hop only | No peer multiaddr | Dial-by-PeerId via hop/circuit | Nightly |
| **N-HARD-DIR** | Directory resolve under partition | Forced topo + directory | Resolve → dial → Wave 1 success | Nightly (when ready) |
| **N-HARD-DHT** | DHT partition escape | Islands + DHT | Lookup → circuit/media | Weekly (when ready) |
| **N-ADMIT-HARD** | Admission on forced topo | hop + stranger/allowlist | Expected reject/accept + counters | Nightly |
| **N-HARD-MHOP-*** | Multi-hop circuit lab | A–R1–R2–B (R1↛B) | A circuit through two nodes ([node-lab DESIGN](../projects/node-lab/DESIGN.md#the-scenarios), later) | After L3.5; weekly |
| **N-RELAY-ROLE** | The relay role serves accounts from outside | `pp-node-plus` + owner, invitee and stranger devices behind NATs | Register, invites, provider receipts (issue, renew, revoke, `registrar_unavailable`), mailbox send / poll / watch, budgets and limits answer as pp-specs' relay contract says | Nightly (node lab N2, N4) |
| **N-VERSIONS** | A node and devices of other versions meet | This commit's node with a released client; a released node with this commit's clients | The marked scenarios pass each way round | Nightly (node lab, NL004) |

The hard lab's ladder (waves 1–7) is replaced by the node lab; where each of its scenarios lands:
[node-lab DESIGN § What the compose labs become](../projects/node-lab/DESIGN.md#what-the-compose-labs-become).

### Inventory (thin)

| ID | Status | Primary evidence |
|----|--------|------------------|
| N-SMOKE | **Covered** | [`scripts/test/pp_node_image_smoke.sh`](../scripts/test/pp_node_image_smoke.sh); release CI L0 |
| N-REACH | **Covered** | [`pp-node-probe`](../src/app/tools/probe/main.cpp); [`scripts/test/pp_node_relay_smoke.sh`](../scripts/test/pp_node_relay_smoke.sh) |
| N-RELAY-PAY | **Covered** (manual) | [`scripts/test/pp_node_relay_pay_smoke.sh`](../scripts/test/pp_node_relay_pay_smoke.sh) (`PP_LEDGER_ROOT`, `PP_LEDGER_BUILD_DIR`: pp-ledger's tools at the ledger pin); in-process: `relay_payments_test`, `relay_payment_watcher_test` |
| N-FANOUT | **Covered** (scaffold) | L2: `pp-node-probe --mode media-fanout` + [`scripts/test/pp_node_fanout_smoke.sh`](../scripts/test/pp_node_fanout_smoke.sh); in-process: `media_relay_service_test` |
| N-ADMIT | **Partial** | gtests (contacts-only / call-scoped); no deploy-profile stranger probe |
| N-CAP-MEDIA | **Covered** (soft scaffold) | `pp-node-probe --mode media-cap` sweep (`--attachers 4,8,12,16` or `--sweep 4:16:4`) + p50/p95; [`scripts/test/pp_node_cap_smoke.sh`](../scripts/test/pp_node_cap_smoke.sh); driver `--suite cap`. Soft SLO: 100% attach for N≤**N₀=8** (first curve: hop participant limit 8; N=12/16 degrade). Hop RSS/FD via `docker stats`. |
| N-CAP-CIRCUIT | **Covered** (soft scaffold) | `pp-node-probe --mode circuit-cap` + [`scripts/test/pp_node_circuit_cap_smoke.sh`](../scripts/test/pp_node_circuit_cap_smoke.sh). Soft SLO: 100% for M≤**M₀=4**; larger M informational. In-process: `ConcurrentBridges`. |
| N-SOAK | **Covered** (scaffold) | `pp-node-probe --mode media-soak` + [`scripts/test/pp_node_soak_smoke.sh`](../scripts/test/pp_node_soak_smoke.sh); driver `--suite soak`. Default **120s**; weekly `PP_NODE_SOAK_SEC=3600`. Fail on hop death or 3 consecutive attach failures. |
| N-CHAOS | **Covered** (scaffold) | [`scripts/test/pp_node_chaos_smoke.sh`](../scripts/test/pp_node_chaos_smoke.sh); driver `--suite chaos`. Kill client mid-attach; `docker restart`; pause/unpause. In-flight streams need not survive restart. |
| N-MIX | **Covered** (scaffold) | The mix smoke: call-hop×2 ∥ N-FANOUT ∥ circuit-cap **M=2**. Combined load stays under N₀=8. Not chaos / cap sweep / soak. Driver `--suite mix`. |
| N-HARD-FORCE | **Scaffold** | [`docker-compose.hard-lab.yml`](../packaging/pp-node/docker-compose.hard-lab.yml) + the force smoke; driver `--suite hard`. Isolation + circuit + media via hop. Moves to the node lab's N1 and N3 (its phase 6). |
| N-HARD-LOSSY | **Scaffold** | The link smoke `--profile lossy`; driver `--suite hard-w2`. Netem both peer legs; N-HARD-FORCE under impairment; one retry. |
| N-HARD-ASYM | **Scaffold** | The link smoke `--profile asym`; `--suite hard-w2`. Netem peer-a only. |
| N-HARD-BW | **Scaffold** | The link smoke `--profile bw`; `--suite hard-w2`. `tbf` both legs; B-HARD-CALL under cap. |
| N-HARD-STALE-ADDR | **Scaffold** | The discovery smoke `--profile stale-addr`; `--suite hard-w3`. Stale direct fails; hop path with real MA. |
| N-HARD-SEED-ONLY | **Scaffold** | The discovery smoke `--profile seed-only`; `--suite hard-w3`. Warm-hop + PeerId-only StartBridge. |
| N-HARD-CGNAT-ISH | **Scaffold** | [`docker-compose.hard-lab-cgnat.yml`](../packaging/pp-node/docker-compose.hard-lab-cgnat.yml) + the NAT smoke; driver `--suite hard-w5`. Dual SNAT; hop public-only; A↛B + hop↛peer-private asserts. Moves to the node lab's N1 (its phase 7); the call phases below to pp-cpp-comms' lab. |
| B-HARD-CALL-NAT | **Scaffold** | Phase-1: answerer `--warm-hop --min-rx-frames`; offerer `--via-hop --peer-id-only`. Status port **18628**. |
| B-HARD-CALL-NAT-PRODUCT / -DIRTY | **Retired** | Probe-local reach copies (`--reach product|bridge`, removed) — replaced by the COLD phases on the product `PeerReachCoordinator`. |
| B-HARD-CALL-NAT-STACK | **Green target** | Phase-4: `--product-stack` CallUiBackend StartCall/Accept/Leave + real Amp CallStack Wire (no BindTestMediaPath mocks). |
| B-HARD-GROUP-ADJUST-NAT / -MOVE-NAT | **Green** | Phases 14–15: second hop `hop2` + per-probe gateway blocks. ADJUST: C cannot reach the planned hop → group forms on hop2 (one adjustment). MOVE: D invited mid-call cannot reach hop1 → owner moves A, B, C, D to hop2 once; 4-way per-publisher RX. |
| B-HARD-GROUP-CALL-NAT | **Green** | Phase-13: 3 product stacks behind 3 symmetric NATs (`peer-c` / `gw-c`); A invites B+C, 2→3 SoftMigrate onto the hop's `media_relay`; probe-enforced per-publisher RX (`--min-rx-streams 2`), guest C leaves, A↔B keep audio. Needs the non-RFC1918 public net. |
| B-HARD-CALL-NAT-COLD / -COLD-DIRTY / -COLD-AWAIT | **Green** | Phases 5–7: product stack with `--signal-dir` (call control via `/share`, no pre-built peer link) — cold `PeerReachCoordinator` reach; dirty book + forced dial miss; offerer uplink delay for a cold answerer Await. ≥ 100 rx frames both sides. Moving to pp-cpp-comms' lab ([node-lab DESIGN](../projects/node-lab/DESIGN.md#what-the-compose-labs-become)) |
| hard-w5 default phase | **all** | `circuit+stack+cold+cold-dirty+cold-await+upgrade+punch+flip+mobile+group+group-adjust+group-move+broadcast` |
| N-HARD-* (other) / N-ADMIT-HARD | **Design** | The node lab: N4 (admission), N5 (DHT, directory), later a circuit through two nodes ([node-lab DESIGN](../projects/node-lab/DESIGN.md#the-scenarios)) |
| N-RELAY-ROLE | **Covered** (node lab) | N2 in [`tools/lab`](../tools/lab/README.md): register, invites, receipts (issue, renew, revoke, `registrar_unavailable` across restarts), the mailbox's send, watch, poll, ack. Budgets and limits: N4 ([node-lab PHASES](../projects/node-lab/PHASES.md)) |
| N-VERSIONS | **Partial** | `tools/lab/run.sh --old-node` / `--old-client` and the nightly's version runs; N1 against the newest release's `pp-node`. The client's runs start with the first release that has it, N2's node run with the first release with `pp-node-plus` |

**Routing mode map** (direct / punch / circuit through a node / the media relay's seats → where each is checked): [node-lab DESIGN § Where each path is checked](../projects/node-lab/DESIGN.md#where-each-path-is-checked). A failed connect's teardown stays a gtest (`call_media_bridge_answerer_start_test`).

---


## Soft designs — N-SOAK / N-CHAOS

Automated harnesses (not PR-blocking):

### N-SOAK

- Topology: packaged hop + churning attach/detach (`--mode media-soak --churn 4`)
- Local default: **T = 120s**. Weekly / pre-release: `PP_NODE_SOAK_SEC=3600`
- Pass: 0 process fatals; hop still accepts attach; fail on hop death or 3 consecutive attach failures
- Tighten later: attach success rate, p95 quote latency, RSS/FD sawtooth bound

### N-CHAOS

| Fault | Expected |
|-------|----------|
| Kill client mid-attach | Hop accepts a new client afterward |
| `docker restart` hop | L0 recovers; L1 re-run green |
| Pause hop (~10s) then unpause | Clients fail cleanly or recover; hop accepts new work |

In-flight streams need not survive restart. In-process Partial coverage remains in Stop/Abort/Detach/corrupt-frame gtests. **N-ADMIT** stays later (gtest policy; no deploy-profile stranger probe).

---
