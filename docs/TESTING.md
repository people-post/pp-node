# Testing pp-node

<!-- Moved from pp-browser's docs/ops with pp-node (capability-repos CR028), 2026-11-28; earlier history is pp-browser's. -->

The node's test purposes. The tiers and layers, and the app's purposes (`B-*`), are pp-browser's
[TEST_STRATEGY.md](https://github.com/people-post/pp-browser/blob/main/docs/ops/TEST_STRATEGY.md) and
[TESTING.md](https://github.com/people-post/pp-browser/blob/main/docs/architecture/TESTING.md). Every test here runs in
CI (`ctest`); the smokes are this repo's `scripts/test/pp_node_*`, run by pp-browser's lab driver
`scripts/test/pp_local_test.sh` (`--suite …` below), which builds or finds this repo at its pin (`PP_NODE_ROOT` for a
checkout). The hard lab's app-side rows (`B-HARD-*`) stay listed here with the lab they share.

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
| **N-HARD-FORCE** | Forced hop: no A↔B route | A \| hop \| B isolated nets | Circuit + media via hop; direct fails | Nightly (when scaffolded) |
| **N-HARD-LOSSY** | Forced hop + link impairment | Wave 1 + netem | Wave 1 still completes; no hop fatal | Nightly / weekly |
| **N-HARD-ASYM** | Asymmetric / outbound-only path | Wave 1 + asym profile | Completes via circuit/dial-back story | Nightly / weekly |
| **N-HARD-STALE-ADDR** | Unusable advertised listen | Forced topo + bad advertise | Hop/book path succeeds; stale direct fails | Nightly |
| **N-HARD-SEED-ONLY** | PeerId + seed/hop only | No peer multiaddr | Dial-by-PeerId via hop/circuit | Nightly |
| **N-HARD-DIR** | Directory resolve under partition | Forced topo + directory | Resolve → dial → Wave 1 success | Nightly (when ready) |
| **N-HARD-DHT** | DHT partition escape | Islands + DHT | Lookup → circuit/media | Weekly (when ready) |
| **N-ADMIT-HARD** | Admission on forced topo | hop + stranger/allowlist | Expected reject/accept + counters | Nightly |
| **N-HARD-MHOP-*** | Multi-hop circuit lab | A–R1–R2–B (R1↛B) | See [HARD_LAB.md](../packaging/pp-node/HARD_LAB.md) Wave 4 | After L3.5; weekly |

Full hard-lab ladder (waves 1–7, BW/NAT/mix/soak IDs): [HARD_LAB.md](../packaging/pp-node/HARD_LAB.md). Delivery: [projects/hard-lab/](https://github.com/people-post/pp-browser/tree/main/projects/hard-lab).

### Inventory (thin)

| ID | Status | Primary evidence |
|----|--------|------------------|
| N-SMOKE | **Covered** | [`scripts/test/pp_node_image_smoke.sh`](../scripts/test/pp_node_image_smoke.sh); release CI L0 |
| N-REACH | **Covered** | [`pp-node-probe`](../apps/node/src/app/node/tools/probe/main.cpp); [`scripts/test/pp_node_relay_smoke.sh`](../scripts/test/pp_node_relay_smoke.sh) |
| N-FANOUT | **Covered** (scaffold) | L2: `pp-node-probe --mode media-fanout` + [`scripts/test/pp_node_fanout_smoke.sh`](../scripts/test/pp_node_fanout_smoke.sh); in-process: `media_relay_service_test` |
| N-ADMIT | **Partial** | gtests (contacts-only / call-scoped); no deploy-profile stranger probe |
| N-CAP-MEDIA | **Covered** (soft scaffold) | `pp-node-probe --mode media-cap` sweep (`--attachers 4,8,12,16` or `--sweep 4:16:4`) + p50/p95; [`scripts/test/pp_node_cap_smoke.sh`](../scripts/test/pp_node_cap_smoke.sh); driver `--suite cap`. Soft SLO: 100% attach for N≤**N₀=8** (first curve: hop participant limit 8; N=12/16 degrade). Hop RSS/FD via `docker stats`. |
| N-CAP-CIRCUIT | **Covered** (soft scaffold) | `pp-node-probe --mode circuit-cap` + [`scripts/test/pp_node_circuit_cap_smoke.sh`](../scripts/test/pp_node_circuit_cap_smoke.sh). Soft SLO: 100% for M≤**M₀=4**; larger M informational. In-process: `ConcurrentBridges`. |
| N-SOAK | **Covered** (scaffold) | `pp-node-probe --mode media-soak` + [`scripts/test/pp_node_soak_smoke.sh`](../scripts/test/pp_node_soak_smoke.sh); driver `--suite soak`. Default **120s**; weekly `PP_NODE_SOAK_SEC=3600`. Fail on hop death or 3 consecutive attach failures. |
| N-CHAOS | **Covered** (scaffold) | [`scripts/test/pp_node_chaos_smoke.sh`](../scripts/test/pp_node_chaos_smoke.sh); driver `--suite chaos`. Kill client mid-attach; `docker restart`; pause/unpause. In-flight streams need not survive restart. |
| N-MIX | **Covered** (scaffold) | [`scripts/test/pp_mix_hop_smoke.sh`](https://github.com/people-post/pp-browser/blob/main/scripts/test/pp_mix_hop_smoke.sh): call-hop×2 ∥ N-FANOUT ∥ circuit-cap **M=2**. Combined load stays under N₀=8. Not chaos / cap sweep / soak. Driver `--suite mix`. |
| N-HARD-FORCE | **Scaffold** | [`docker-compose.hard-lab.yml`](../packaging/pp-node/docker-compose.hard-lab.yml) + [`scripts/test/pp_hard_force_smoke.sh`](https://github.com/people-post/pp-browser/blob/main/scripts/test/pp_hard_force_smoke.sh); driver `--suite hard`. Isolation + circuit + media via hop. |
| N-HARD-LOSSY | **Scaffold** | [`pp_hard_link_smoke.sh`](https://github.com/people-post/pp-browser/blob/main/scripts/test/pp_hard_link_smoke.sh) `--profile lossy`; driver `--suite hard-w2`. Netem both peer legs; N-HARD-FORCE under impairment; one retry. |
| N-HARD-ASYM | **Scaffold** | `pp_hard_link_smoke.sh --profile asym`; `--suite hard-w2`. Netem peer-a only. |
| N-HARD-BW | **Scaffold** | `pp_hard_link_smoke.sh --profile bw`; `--suite hard-w2`. `tbf` both legs; B-HARD-CALL under cap. |
| N-HARD-STALE-ADDR | **Scaffold** | [`pp_hard_disco_smoke.sh`](https://github.com/people-post/pp-browser/blob/main/scripts/test/pp_hard_disco_smoke.sh) `--profile stale-addr`; `--suite hard-w3`. Stale direct fails; hop path with real MA. |
| N-HARD-SEED-ONLY | **Scaffold** | `pp_hard_disco_smoke.sh --profile seed-only`; `--suite hard-w3`. Warm-hop + PeerId-only StartBridge. |
| N-HARD-CGNAT-ISH | **Scaffold** | [`docker-compose.hard-lab-cgnat.yml`](../packaging/pp-node/docker-compose.hard-lab-cgnat.yml) + [`pp_hard_nat_smoke.sh`](https://github.com/people-post/pp-browser/blob/main/scripts/test/pp_hard_nat_smoke.sh); driver `--suite hard-w5`. Dual SNAT; hop public-only; A↛B + hop↛peer-private asserts. |
| B-HARD-CALL-NAT | **Scaffold** | Phase-1: answerer `--warm-hop --min-rx-frames`; offerer `--via-hop --peer-id-only`. Status port **18628**. |
| B-HARD-CALL-NAT-PRODUCT / -DIRTY | **Retired** | Probe-local reach copies (`--reach product|bridge`, removed) — replaced by the COLD phases on the product `PeerReachCoordinator`. |
| B-HARD-CALL-NAT-STACK | **Green target** | Phase-4: `--product-stack` CallUiBackend StartCall/Accept/Leave + real Amp CallStack Wire (no BindTestMediaPath mocks). |
| B-HARD-GROUP-ADJUST-NAT / -MOVE-NAT | **Green** | Phases 14–15 (V050 gt4/gt5): second hop `hop2` + per-probe gateway blocks. ADJUST: C cannot reach the planned hop → group forms on hop2 (one adjustment). MOVE: D invited mid-call cannot reach hop1 → owner moves A, B, C, D to hop2 once; 4-way per-publisher RX. |
| B-HARD-GROUP-CALL-NAT | **Green** | Phase-13: 3 product stacks behind 3 symmetric NATs (`peer-c` / `gw-c`); A invites B+C, 2→3 SoftMigrate onto the hop's `media_relay`; probe-enforced per-publisher RX (`--min-rx-streams 2`), guest C leaves, A↔B keep audio. Needs the non-RFC1918 public net (HL006). |
| B-HARD-CALL-NAT-COLD / -COLD-DIRTY / -COLD-AWAIT | **Green** | Phases 5–7: product stack with `--signal-dir` (call control via `/share`, no pre-built peer link) — cold `PeerReachCoordinator` reach; dirty book + forced dial miss; offerer uplink delay for a cold answerer Await. ≥ 100 rx frames both sides. [HARD_LAB.md](../packaging/pp-node/HARD_LAB.md) |
| hard-w5 default phase | **all** | `circuit+stack+cold+cold-dirty+cold-await+upgrade+punch+flip+mobile+group+group-adjust+group-move+broadcast` |
| N-HARD-* (other) / N-ADMIT-HARD | **Design** | [HARD_LAB.md](../packaging/pp-node/HARD_LAB.md); [projects/hard-lab/](https://github.com/people-post/pp-browser/tree/main/projects/hard-lab) |

**Routing mode map** (direct / punch / circuit hop / SFU `media_relay` / ConnectFailed teardown → tier): [HARD_LAB.md § Routing mode coverage](../packaging/pp-node/HARD_LAB.md#routing-mode-coverage-success-oracles).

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
