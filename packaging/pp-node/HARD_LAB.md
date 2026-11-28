# Hard lab — forced-hop / NAT / impairment design

**Status:** Wave 1–2 scaffold green; Wave 3 discovery scaffold (**N-HARD-STALE-ADDR** / **SEED-ONLY**) via `--suite hard-w3`; DIR/DHT/ADMIT-HARD still gated  
**Tier:** ops / Tier C (multi-netns smoke)  
**Doctrine:** [TESTING.md](https://github.com/people-post/pp-browser/blob/main/docs/architecture/TESTING.md)  
**Purposes / CI:** [TEST_STRATEGY.md](https://github.com/people-post/pp-browser/blob/main/docs/ops/TEST_STRATEGY.md) (`N-HARD-*`, `B-HARD-*`)  
**Delivery tracking:** [projects/hard-lab/](https://github.com/people-post/pp-browser/tree/main/projects/hard-lab/)  
**Complements:** [IMAGE_SMOKE.md](IMAGE_SMOKE.md) (L0–L2 on host-published hop — does **not** force A↛B)

Loopback compose and ADP loss matrices own policy and wire semantics. This lab owns **namespace truth**: peers that cannot talk directly must discover and use hop paths under optional link impairment.

---

## Goal

Simulate a **hard local deployment** so thin peers must:

1. Fail (or never attempt) direct A↔B
2. Find a usable path via hop (seed / book / directory / DHT — per scenario)
3. Complete **circuit** (chat/control) and/or **media_relay** (call frames)
4. Optionally survive lossy links, stale addrs, multi-hop brokers, and product lifecycle stress

**Clients:** `pp-node-probe` / `pp-call-probe` (thin). Full GUI is out of scope.

---

## Relation to relay-smoke (L0–L2)

| Lab | Shape | Proves |
|-----|-------|--------|
| `docker-compose.relay-smoke.yml` | Hop in Docker; probes on **host** | Packaged hop + outside dial (N-REACH / N-FANOUT) |
| **Hard lab** (planned) | A, hop, B in **isolated nets**; no A↔B route | Forced hop + discovery + impairments |

Do **not** run hard-lab compose and relay-smoke on conflicting published ports without remapping. Prefer a separate compose family: `docker-compose.hard-lab.yml` (name TBD at implement time).

---

## Topology (Wave 1 minimum)

```text
        [net-a]              [net-hop]             [net-b]
     peer-a (thin) ──x──     hop (pp-node)     ──x── peer-b (thin)
           \                    ↑                    /
            \_____ only UDP/Amp to hop allowed _____/
```

- Three Docker networks (or equivalent netns).
- Hop attached to `net-a` and `net-b` (dual-homed) **or** a small router container; peers are **not** on a shared network.
- Firewall / absent route ensures **direct A↔B fails**.
- Status HTTP may stay on an ops network or published to the driver host for `/healthz` only.

### Multi-hop extension (Wave 4)

```text
A ──► R1 ──x──► B     (R1 cannot dial B)
A ──► R1 ──► R2 ──► B (R1 brokers upstream; A configures R1 only)
```

See [MULTI_HOP_CIRCUIT.md](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/projects/media-hop-reachability/MULTI_HOP_CIRCUIT.md). Prefer loopback multi-host for protocol correctness first; hard lab proves netns + packaging of the same shape.

---

## Orthogonal profile axes

Scenarios are **profiles** on one harness, not one-off mega-composes.

| Axis | Values (initial) |
|------|------------------|
| `topo` | `force` (single hop), `mhop` (R1+R2), later `cgnat`, `hairpin` |
| `link` | `clean`, `lossy`, `asym`, `bw` |
| `disco` | `static` (seed/hop known), `stale`, `seed-only`, `dir`, `dht` |

**Not every cell is a CI job.** Sparse [release set](#sparse-release-set) below.

### Link profiles (`tc netem` / `tbf` on peer veth)

Applied on **peer-a / peer-b** (`cap_add: NET_ADMIN`; `iproute2` in `Dockerfile.hard-peer`). Helpers: `pp_hard_link_apply` in `pp_hard_lab_lib.sh`.

| Profile | Intent (starting knobs; tune with evidence) |
|---------|-----------------------------------------------|
| `clean` | No impairment (Wave 1) |
| `lossy` | ~3% loss, ~75 ms ±15 ms on **both** A↔hop and B↔hop |
| `asym` | Impaired **peer-a** only (~5% loss, ~150 ms ±20 ms); peer-b clean |
| `bw` | `tbf` 512 kbit on both peer legs |

Env overrides: `PP_HARD_LOSSY_NETEM`, `PP_HARD_ASYM_NETEM`, `PP_HARD_BW_TBF`.

Flake policy: topology-force scenarios should be **deterministic**; netem may allow **one retry**.

---

## Scenario ladder (waves)

Wave 0 is prerequisite (already largely landed). Hard lab **starts** at Wave 1.

### Wave 0 — Prerequisites (not hard-lab work)

| Owns | Evidence |
|------|----------|
| Loopback partition / circuit+media | `circuit_*_compose_test`, `loopback_partition_fixture` |
| L0–L2 / `N-FANOUT` | [IMAGE_SMOKE.md](IMAGE_SMOKE.md) |
| `B-CALL-HOP` / msg-call-hop | thin probes + `pp_local_test.sh` |
| ADP loss / path migrate | L1 / A-INT matrices |

### Wave 1 — Forced hop (clean links)

| # | ID | Pass |
|---|----|------|
| 1 | **N-HARD-FORCE** | Circuit payload A→B via hop; media quote+attach+≥1 frame each way; direct A↔B fails |
| 2 | ~~**B-HARD-CALL**~~ | **Retired** (2026-09-30): #3 is the same call plus chat — [§ Retired scenarios](#retired-scenarios) |
| 3 | **B-HARD-MSG+CALL** | Chat during/after call (circuit chat + media hop) on forced topo |

**First implementation milestone:** #1 then #2–3. Driver sketch: `pp_local_test.sh run --suite hard`.

### Wave 2 — Path quality

| # | ID | Profile | Pass |
|---|----|---------|------|
| 4 | **N-HARD-LOSSY** | `link=lossy` | Wave 1 completes within budget; no hop fatal |
| 5 | ~~**N-HARD-ASYM**~~ | `link=asym` | **Retired** (2026-09-30): ran the same force smoke as LOSSY with no asymmetric-specific gate — [§ Retired scenarios](#retired-scenarios) |
| 5b | **N-HARD-BW** | `link=bw` | Call stays up or fails clean; chat not starved forever (soft SLO later) |

Compose existing **N-CHAOS** onto Wave 1 topo when useful (hop kill/pause); do not invent a parallel chaos ID.

### Wave 3 — Discovery & address truth

| # | ID | Situation | Pass |
|---|----|-----------|------|
| 6 | **N-HARD-STALE-ADDR** | Peer advertises unusable listen | Direct via stale fails; book/hop path succeeds |
| 7 | **N-HARD-SEED-ONLY** | PeerId + seed/hop only (no peer multiaddr) | Dial-by-PeerId via hop/circuit succeeds |
| 8 | **N-HARD-DIR** | Directory returns PeerId (+ optional stale hint) | Resolve → dial → Wave 1 success |
| 9 | **N-HARD-DHT** | Islands + DHT escape hint | Lookup → usable path → circuit/media |
| 10 | **N-ADMIT-HARD** | Stranger vs allowlist on forced topo | Expected accept/reject + status counters |

Order: 6 → 7 → 8 → 9. Admission (#10) may parallel 6–7. Extends today’s partial **N-ADMIT**.

### Wave 4 — Multi-hop circuit (after L3.5 / ns3)

| # | ID | Pass |
|---|----|------|
| 11 | **N-HARD-MHOP-PATH** | A↔R1 OK, R1↛B, R1↔R2↔B; opaque session via R1; A never configures R2 |
| 12 | **B-HARD-MHOP-CALL** | Invite→Leave on brokered path; A sees/pays R1 only (policy assert soft at first) |
| 13 | **N-HARD-MHOP-LOOP** | Cycle / `max_hops` exceeded → reject cleanly; no hang |
| 14 | **N-HARD-MHOP-REPICK** | Kill/pause R2 → fail clean or R1 re-pick within documented bounds |

**Non-goal:** multi-SFU media bitpaths (one subcontracted media hop — [MULTI_HOP_CIRCUIT.md](https://github.com/people-post/pp-cpp-mesh/blob/main/docs/projects/media-hop-reachability/MULTI_HOP_CIRCUIT.md)).

### Wave 5 — NAT shapes (weekly / manual heavy)

| # | ID | Shape | Pass / caveat |
|---|----|-------|---------------|
| 15 | **N-HARD-CGNAT-ISH** | Separate SNAT gateways; no inbound without hop | Forced hop works; not every carrier CGNAT quirk; **does not claim ACP punch / symmetric NAT** |
| 16 | **N-HARD-HAIRPIN** | Both peers behind same NAT; hairpin may fail | Direct **or** hop fallback — **product policy must be explicit** before coding |
| 17 | **N-HARD-UPNP** | UPnP/PCP mock or router lab | Reachability → Reachable; optional direct (org public hop may skip) |
| 18 | **N-HARD-V6** | IPv6-only island ↔ dual-stack hop | Only if v6 listen is product-real |
| 19 | **N-HARD-PATH-MIGRATE** | Change egress mid-call | Survive or clean renegotiate; Tier A/B own wire semantics |

**Hole punch:** the gateways run an explicit NAT mapping ([HL005](https://github.com/people-post/pp-browser/blob/main/projects/hard-lab/DECISIONS.md)): **symmetric** by default (`MASQUERADE --random-fully` — punching can never land, so phases 1–8 stay relay-shaped and a punch miss → circuit is success there) or **cone** (port-preserving, punchable) for the punch phases 9–10. Both drop unsolicited WAN input at the gateway itself, as real routers do; accepting it made MASQUERADE remap our own outbound port whenever the peer's first punch packet arrived early, so every punch failed for a reason no real NAT has. Other measured NAT shapes (port-restricted with random ports, hairpin, CGNAT pools) remain Wave 7 **N-HARD-HOLEPUNCH**.


**Landed (scaffold):** `docker-compose.hard-lab-cgnat.yml` + `Dockerfile.hard-gw` + `pp_hard_nat_smoke.sh` / `--suite hard-w5`.
SNAT gateways per peer (a, b; c for the group phase); hop on the public net only — **198.18.117.0/24**, not RFC1918, so the product sees a public hop ([HL006](https://github.com/people-post/pp-browser/blob/main/projects/hard-lab/DECISIONS.md)); `--min-rx-frames` duplex gate.
- ~~Phase-1 **B-HARD-CALL-NAT**~~ (retired 2026-09-30, [§ Retired scenarios](#retired-scenarios)): answerer `--warm-hop` + offerer `--via-hop --peer-id-only`
- ~~Phase-2 **B-HARD-CALL-NAT-PRODUCT** / Phase-3 **B-HARD-CALL-NAT-DIRTY**~~ — **retired** (2026-09-26): they ran probe-local copies of the reach logic (`--reach product|bridge`, removed). The COLD phases below drive the product `PeerReachCoordinator` instead; the old DIRTY probe also re-warmed the hop after its forced dial miss, which hid a real glare bug the product path hit.
- Phase-4 **B-HARD-CALL-NAT-STACK**: `--product-stack` (CallStack+CallUiBackend StartCall/Accept/Leave over Amp chat delivery + real `OnMeshServicesStarted` Wire / AmpCircuitHopReach; no FakeCircuit / BindTestMediaPath). Ready-file line1=peer MA, line2=account; offerer `--peer-account`.
- ~~Phase-5 **B-HARD-CALL-NAT-COLD**~~ (retired 2026-09-30: COLD-DIRTY carries every gate, [§ Retired scenarios](#retired-scenarios)): product stack with `--signal-dir /share/sig-<call>` on both probes — call control goes through files on the shared mount (relay-inbox stand-in), so **no peer link exists when media starts**. Gate: offerer `PeerReachCoordinator` logs `reach start … mode=reach` (a cold reach, not the reuse shortcut Phase-4 takes because Amp-chat signaling pre-builds the circuit) and ≥ `PP_HARD_NAT_COLD_MIN_RX` (100) audio frames received on **both** sides.
- Phase-6 **B-HARD-CALL-NAT-COLD-DIRTY**: as COLD plus offerer `--dirty-book --force-dial-fail` (answerer's private MA registered, then one EnsureAssociation miss that leaves dial backoff armed — the product must heal it; nothing re-warms the hop). Gates add the forced miss and the H010 branch: `skip EnsureAssociation private Preferred (seed parked)`.
- Phase-7 **B-HARD-CALL-NAT-COLD-AWAIT**: as COLD with offerer uplink `PP_HARD_NAT_COLD_AWAIT_NETEM` (default `delay 250ms`) so the answerer's media starts before the offerer's circuit lands. Gate adds answerer `reach start … mode=await` (punch-only, waits for the offerer's circuit).
- Phase-8 **B-HARD-BCAST-NAT** (live broadcast, [media-client-layers l5c](https://github.com/people-post/pp-browser/blob/main/projects/media-client-layers/PHASES.md)): `pp-call-probe --role broadcaster` on peer-a goes live through the hop's `media_relay` with the product `BroadcastHub` (capture-only engine, real ticket server); two `--role viewer` probes on peer-b take the Live tip from `/share/bcast.ready` (announce push is Spine D), fetch a ticket from the NATed publisher (circuit via the hop), ask the hop for admission (pp-node refuses the unserved RPC at once — pp-cpp-amp ≥ v2.3.0 — so they attach directly) and attach receive-only. Gate: each viewer decodes ≥ `PP_HARD_NAT_BCAST_MIN_RX` (100) audio frames; the broadcaster never fails. Both viewers share peer-b's NAT; the redirect ladder needs an admission-serving relay (B1).
- Phase-9 **B-HARD-CALL-NAT-UPGRADE** ([call-path-resilience](https://github.com/people-post/pp-browser/blob/main/projects/call-path-resilience/PHASES.md) k7): gateways **cone** and the gateway↔gateway path blackholed, so the COLD call starts relayed. A choreographer beside the offerer opens the path after the first direct-upgrade attempt misses on it; the +20 s attempt must punch and move the live call onto the direct link on **both** ends (make-before-break, the relay kept as warm standby); 3 s later the direct path is blackholed again and the call must **fail over to the relayed standby** — audio gated by the 3 s RX-stall check throughout (`PP_HARD_NAT_UPGRADE_HOLD_MS`, default 45 s).
- ~~Phase-10 **B-HARD-CALL-NAT-PUNCH**~~ (retired 2026-09-30: FLIP starts on a landed punch, [§ Retired scenarios](#retired-scenarios)) (k7): gateways **cone**, nothing blocked. The call-start punch lands and media rides the punched link. Both ends dial in a punch, so two associations come up and the dual-dial election may drop the one the call bound first: the call must move to the winner without ever showing `Reconnecting` (quiet rebind, [K011](https://github.com/people-post/pp-browser/blob/main/projects/call-path-resilience/DECISIONS.md)) and never fall back to the relay. Audio ≥ `PP_HARD_NAT_COLD_MIN_RX` both ways.
- Phase-11 **B-HARD-CALL-NAT-FLIP** (k5 / k6): gateways **cone**, call-start punch → media on the direct link, and the offerer adds a relayed standby (K003, "relay standby up"); then peer-a moves to another private address (`pp_hard_cgnat_flip_peer_a_addr away`: new source address → new NAT mapping, the direct path dies). Gates: peer-a's `NetworkMonitor` reports the attachment change, the dead direct link is dropped (`network-changed` by the probe, or `transport-failed` when a send in the address gap fails at the OS), the call **fails over onto its relay standby** (whose carrier survived: the probe from the new address moved its path) and never shows `Reconnecting`; audio both ways; RX stall ≤ `PP_HARD_NAT_FLIP_RX_STALL_MS` (12 s). Measured: failover 1.5 s after the flip (2.3 s via re-anchor before the standby existed).
- ~~Phase-12 **B-HARD-CALL-NAT-MOBILE**~~ (retired 2026-09-30: PRIVATE proves the same "policy keeps a landable punch relayed", [§ Retired scenarios](#retired-scenarios)) (k6): gateways **cone** (a punch would land), offerer `--mobility mobile`. Gates: the answerer learns the class from the invite's `caps.mobility` and awaits the circuit without punching (`await without punch (path policy)`), the offerer never punches for an upgrade, media stays relayed, audio both ways. The same topology without the pin is Phase-10 PUNCH (direct) — the override flips behaviour on one machine.
- ~~Phase-13 **B-HARD-GROUP-CALL-NAT**~~ (retired 2026-09-30: GROUP-MOVE covers group formation and more, [§ Retired scenarios](#retired-scenarios)) (p2p-av-calls N≥3; in-process twin **B-GROUP-CALL**): three product stacks, each behind its own symmetric NAT (`peer-c` / `gw-c` added, HL006), call control via `/share`. A invites B and C; B accepts at once (N=2 → 1:1 cold reach), C after `PP_HARD_NAT_GROUP_ACCEPT_DELAY_MS` (8 s, N=3) → the initiator SoftMigrates onto the hop's `media_relay` and fans out `CallSfuAttach`; B and C attach. Gates: offerer log `SoftMigrate fan-out CallSfuAttach hop=<lab hop>`; `AttachLocalToSfu StartDuplex` on all three; **per-publisher** RX on every side (`--min-rx-streams 2`: each other participant ≥ `PP_HARD_NAT_GROUP_STREAM_RX` (50) frames within one 3 s window — a stale pre-migrate 1:1 stream cannot count); C then leaves (`--leave-after-gate-ms`) and A↔B keep audio (5 s RX-stall gate) until A's Leave ends B.
- ~~Phase-14 **B-HARD-GROUP-ADJUST-NAT**~~ (retired 2026-09-30, [§ Retired scenarios](#retired-scenarios)) (V050 gt4): as Phase-13 with a **second hop** (`hop2`, 198.18.117.3; peers learn it via `--extra-hop`). C's probe is blocked from hop1 at gw-c (`pp_hard_cgnat_block_probe_to`: drops the probe's private source + listen port toward the hop, before SNAT). While ringing C's quote to the planned hop (hop1) fails, its CallAccept reports it, and the initiator makes the **one adjustment**: the group forms on hop2 and nobody attaches to hop1. Gates: `group hop adjustment … → hop2`, C's `hop probe … hop1 ok=0`, every probe attaches hop2 and never hop1, per-publisher RX 2 streams.
- Phase-15 **B-HARD-GROUP-MOVE-NAT** (V050 gt5): A, B, C form on hop1; A invites **D** mid-call (`--invite-later`; a second probe in peer-c blocked from hop1). D's attach fails, it reports to the owner, the owner moves the whole group to hop2 once (`Hop hint re-pick prefer=hop2`) and B, C follow (`owner moved the group hop1 → hop2`). Per-publisher RX **3** streams on all four; then everyone leaves after its gate, the initiator first (the rest keep the hop).
- In COLD / COLD-DIRTY the answerer legitimately needs no reach of its own (it reuses the offerer's circuit or joins the offerer's live bundle); the audio gate proves it connected.
- Runtime knobs (`pp_hard_lab_lib.sh`): `pp_hard_cgnat_set_nat symmetric|cone`, `pp_hard_cgnat_block_p2p on|off`, `pp_hard_cgnat_flip_peer_a_addr away|back`; `pp_hard_cgnat_ensure_up` restores symmetric, unblocked and peer-a's address, so a run that died mid-phase cannot leak into the next.

- **B-HARD-CALL-NAT-PRIVATE** ([privacy](https://github.com/people-post/pp-browser/tree/main/projects/privacy/) T1): gateways **cone**, the answerer on `--direct-connections contacts` and the offerer not its contact (a stranger's call). Gates: the answerer's reach runs with `exclude_direct=1` (its punches declined: `punch target declined` / `signaling punch declined`), no direct link comes up, media never moves onto a direct path, audio both ways over the relay. The probes otherwise disclose to `everyone` (`--direct-connections` / `PP_PROBE_DIRECT_CONNECTIONS`).

Default `--phase all` (stack+cold-dirty+cold-await+upgrade+flip+private+group-move+broadcast); retired phase names fail with a pointer to [§ Retired scenarios](#retired-scenarios). Reproduce mode: `PP_HARD_NAT_CALL_EXPECT=fail`.

### Retired scenarios

**Rule:** one hard-lab scenario per **major purpose** — what only a real NAT / network topology can prove. When two scenarios share it, keep the harder one and pin what distinguished the other in gtests ([TESTING.md § Decision rules](https://github.com/people-post/pp-browser/blob/main/docs/architecture/TESTING.md#decision-rules)). Retired 2026-09-30:

| Retired | Purpose kept by | Difference pinned in gtests |
|---------|-----------------|-----------------------------|
| B-HARD-CALL (W1) | B-HARD-MSG+CALL (same call + chat) | — (strict superset) |
| N-HARD-ASYM (W2) | N-HARD-LOSSY | — (no asymmetric-specific gate) |
| W5 circuit (B-HARD-CALL-NAT) | COLD-DIRTY (reach by PeerId behind SNAT) | `AmpCircuitCallMediaComposeTest.PeerIdOnlyPrefersConnectedOverStalePrivatePreferred` |
| W5 cold | COLD-DIRTY (every COLD gate + the dirty book) | `PeerReachCoordinatorTest.ReachSkipsPrivateDialAfterASuccessfulSeedPark`, `…ReachStillDialsPrivateWhenTheSeedParkFails`, `…ReachPivotsToCircuitAfterDialBudget` |
| W5 punch | FLIP (starts on a landed call-start punch) | `AmpPunchCoordinatorTest.DualDialRaceElectsSingleConnectedSession`, `CallMediaLegCoordinatorTest.DualDialExactlyOneAdoptEachSide`, `CallPathMigrationTest.LostLinkWithAnotherLinkToThePeerRebindsQuietly` |
| W5 mobile | PRIVATE (policy keeps a landable punch relayed) | `CallPathPolicyTest.PairTable`, `CallUiBackendStackTest.InviteMobilitySetsTheCallsPolicy` / `…PinnedMobilityRidesTheAcceptAndSetsThePolicy`, `CallDirectPathTest.MobilePairAnswererDoesNotPunch` / `…MobilePairStaysOnTheRelayUntilThePolicyAllowsAnUpgrade`, `PeerReachCoordinatorTest.AwaitWithoutPunchWaitsForThePeersCircuit`, `CallControlCodecTest.CapsMobilityRoundTripsWithoutAVersionBump` |
| W5 group | GROUP-MOVE (forms on hop1 first, then more) | `CallGroupStackComposeTest.ThreeWayCallSoftMigratesOntoOneHop`, `…GuestLeaveKeepsRemainingPairThenInitiatorLeaveEndsAll` |
| W5 group-adjust | GROUP-MOVE (a joiner that cannot reach the hop) | `CallGroupStackComposeTest.OneAdjustmentWhenTheJoinerCannotReachThePlannedHop`, `…RosterBeforeTheAcceptStillMakesTheAdjustment`, `GroupHopAtJoinTest.OneAdjustmentToTheFirstRankedHopEveryReporterReached` |

Accepted loss: the group phase's 5 s RX-stall gate after a guest leaves (timing evidence, not policy); GROUP-MOVE's per-publisher window gate stands.

### Routing mode coverage (success oracles)

Orthogonal to Wave topology. **Reach modes** (how A gets a PeerLink to B) ≠ **media topology** (Bridge 1:1 vs SoftMigrate `media_relay` SFU). Org HTTP call-control relay is signaling only — not a media path.

| Mode | Product meaning | Cheapest oracle | Hard-lab / NAT |
|------|-----------------|-----------------|----------------|
| **Direct** | PeerLink Connected on usable MA; `path=direct` | loopback / LAN smoke | optional sanity |
| **Punch** | ACP sync → upsert → Connected (`path=punched` or promote direct) | L3.25 punch compose / gtest (dual-dial + window expiry) | Phase-2 product: punch miss OK if circuit wins; **no CGNAT punch claim** |
| **Circuit hop** | Nested Session over circuit carrier; `path=circuit` | `amp_circuit_*` compose | **Primary** B-HARD-CALL-NAT / DIRTY / PRODUCT |
| **SFU `media_relay`** | N≥3 SoftMigrate attach (blind hop) | `call_group_stack_compose_test` (**B-GROUP-CALL**: 3–4 CallStacks, 2→3 SoftMigrate, planned hop, adjustment, later-join move, per-publisher RX) + media_relay loopback | **B-HARD-GROUP-CALL-NAT** / **-ADJUST-NAT** / **-MOVE-NAT** (Phases 13–15: two hops, per-probe blocks) |
| **ConnectFailed teardown** | Chrome fail + engine stop; clean Abort/shutdown | **gtest** (`call_media_bridge_answerer_start_test`) | not a hard-lab purpose |

Hard-lab stays **success-first** (dirty book → circuit → duplex). Failure handling promotes downward to gtest ([TESTING.md](https://github.com/people-post/pp-browser/blob/main/docs/architecture/TESTING.md)).

### Wave 6 — Product stress on hard topology

Same Wave 1 nets; harder product criteria (reuse B-* meanings):

| # | ID | Combines | Pass |
|---|----|----------|------|
| 20 | **B-HARD-TEARDOWN** | B-TEARDOWN × forced hop | K cycles; no orphan listen; K+1 works |
| 21 | **B-HARD-CONFLICT** | B-CONFLICT × forced hop | Busy / end-and-accept across nets |
| 22 | **N-HARD-MIX** | Allowlisted parallel children | Each child keeps criteria; hop healthy |
| 23 | **N-HARD-SOAK** | Wave 1 + light loss + churn T | 0 fatal; still accepts; FD/RSS bounded |
| 24 | **B-HARD-MOBILE-LISTEN** | N025 ephemeral listen profile | Dial-by-PeerId during “foreground Wi‑Fi” lab profile |

Phones / real ISP NAT = **manual dogfood**, not automated Wave 6.

### Wave 7 — Horizons (placeholders)

| # | ID | Trigger |
|---|----|---------|
| 25 | **N-HARD-LEDGER-DIR** | On-chain name → PeerId is product path |
| 26 | **N-HARD-PAID-BROKER** | Quote/settle/SLA must be lab-visible |
| 27 | **N-HARD-HOLEPUNCH** | Stack ships hole punch — **started:** cone-NAT UPGRADE / PUNCH phases in Wave 5 ([HL005](https://github.com/people-post/pp-browser/blob/main/projects/hard-lab/DECISIONS.md)); other NAT shapes still open |
| 28 | **N-HARD-MULTI-HOP-MEDIA** | Group calls: still **non-goal**. Broadcast: after peer-scoped-broadcast Spine F / B1 ([MEDIA_TREE.md](https://github.com/people-post/pp-browser/blob/main/projects/peer-scoped-broadcast/MEDIA_TREE.md)) |
| 29 | Real multi-operator WAN | Never the only gate |

---

## Sparse release set

Once Wave 1–3 exist, default nightly/pre-release sparse set:

1. `N-HARD-FORCE`
2. `B-HARD-MSG+CALL`
3. `N-HARD-LOSSY`
4. `N-HARD-STALE-ADDR`
5. `N-HARD-MHOP-PATH` — **when L3.5 lands**

Everything else: weekly, manual, or on-demand.

---

## Cross-cutting rules

1. One compose family + many scenario scripts/profiles.
2. Binary product outcomes first; capacity curves stay `N-CAP-*`.
3. Do not re-assert codec/SM detail already covered in gtests (`covered-below`).
4. Do not claim “NAT tested” because a hop port is published to the host.
5. When hard lab finds a **policy** bug (not pure netns/packaging), promote a cheaper gtest — [TESTING.md § When a higher tier finds a bug](https://github.com/people-post/pp-browser/blob/main/docs/architecture/TESTING.md#when-a-higher-tier-finds-a-bug). Example: nested-chat reachability → `AmpDirectChatCircuitNestedTest`.
6. Pass/fail and cadence for purposes live in [TEST_STRATEGY.md](https://github.com/people-post/pp-browser/blob/main/docs/ops/TEST_STRATEGY.md); this file owns topology/profiles/ladder detail.

---

## Implementation sketch

```text
packaging/pp-node/docker-compose.hard-lab.yml   # nets + hop + peer-a/b (NET_ADMIN)
packaging/pp-node/Dockerfile.hard-peer          # Debian peer sidecar for host probes
scripts/test/pp_hard_lab_lib.sh                 # topology + link profile helpers
scripts/test/pp_hard_force_smoke.sh             # N-HARD-FORCE runner
scripts/test/pp_hard_call_smoke.sh              # B-HARD-CALL / MSG+CALL
scripts/test/pp_hard_link_smoke.sh              # Wave 2: --profile lossy|asym|bw
scripts/test/pp_hard_disco_smoke.sh             # Wave 3: --profile stale-addr|seed-only
scripts/test/pp_local_test.sh run --suite hard       # Wave 1 entry
scripts/test/pp_local_test.sh run --suite hard-w2    # Wave 2 entry
scripts/test/pp_local_test.sh run --suite hard-w3    # Wave 3 entry
pp-node-probe --mode bridge-target|bridge-via-hop|direct-expect-fail|media-recv|media-send
```

**Landed (Wave 1):** isolation + circuit/media force + product call + chat-during-call on forced nets.  
**Landed (Wave 2 scaffold):** netem/tbf profiles + `N-HARD-LOSSY` / `ASYM` / `BW` via `--suite hard-w2`.  
**Landed (Wave 3 scaffold):** `N-HARD-STALE-ADDR` / `SEED-ONLY` via `--suite hard-w3` (DIR/DHT/ADMIT-HARD still gated).  
**Landed (Wave 5 scaffold):** dual-SNAT CGNAT-ish + B-HARD-CALL-NAT (+PRODUCT punch→circuit) via `--suite hard-w5`.  
**Next:** Wave 3 remainder when directory/DHT/admit hooks exist — see [projects/hard-lab/PHASES.md](https://github.com/people-post/pp-browser/blob/main/projects/hard-lab/PHASES.md).
