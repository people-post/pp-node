# A node at home — current state

**2026-12-16:** hn1 (packages) built. The claim's contract is accepted (pp-specs `contracts/relay/CLAIM.md`, and
`relays` in `LINK.md`; Hongwei, 2026-12-16); pp-cpp-core v7.2.0 has its codec and client. hn2 is built
(steps 1–5; the app's side of the claim is fl1's). The first loop carries messages through the node, calls as today.
**2026-12-18:** hn3 (the owner's status) built: up, reachable, in use and payment, on the page and in `/status`. hn5's
relayed rung fixed: the node parks on its seeds when nothing else reaches it (step 1 below).
**2026-12-19:** hn6 (named parties, pp-specs NS018) designed: HN009–HN011 accepted (Hongwei, 2026-12-19), DESIGN § 8.
Built on pp-cpp-mesh v14.6.0 (lib-v3.12.0's pins), one pull request; the steps below.

**hn2, step by step** (built):

1. **The kept PIN.** The PIN comes from `--pin`, `PP_PIN` or the kept PIN file, in that order. The file is written
   once, mode 0600: in its own state folder on a systemd install, in a second named volume with compose, and in the
   data volume on a one-volume container screen ([HN004's detail](DECISIONS.md#hn004--the-pin-is-kept-for-unattended-restarts-and-the-page-says-what-it-protects)).
   *Done:* `src/app/NodeKeptPin.h` reads and keeps it at `PP_NODE_PIN_FILE`, else `<data dir>/pp-node-pin`; a start
   uses it after `--pin` and `PP_PIN`, and refuses one that others can read. The page writes it in step 2; the unit
   and compose set its place in step 4.
2. **First-run mode.** No PIN from any of the three and no identity: the node serves the setup page on the home
   network (the status port, bound to the LAN in this mode). It takes the PIN twice (at least six digits), keeps it,
   and continues the start in the same process. Only clients on private addresses get answers, and a form post must
   come from the page itself.
   *Done:* `src/app/NodeHomePage.h`, on with `--first-run` / `PP_NODE_FIRST_RUN` (a server without a PIN still fails
   its start; the home packages turn it on in step 4). It also asks once, and keeps again, the PIN of a node whose
   kept PIN file was lost (HN004's detail). After the start the page shows the node running, its PeerId, and what
   its PIN's place protects. A Host that is not a home name is refused too (a rebound name).
3. **The reset.** A `pp-node-reset` file (its path a setting, the boot partition on a Pi image), `PP_NODE_RESET=1`
   in a container screen, or `pp-node operator reset`. At the next start the node moves its profile and the kept PIN
   aside into a dated folder and starts in first-run mode.
   *Done:* `src/app/NodeReset.h`; `PP_NODE_RESET_FILE` names the file, and each `PP_NODE_RESET` value resets once
   (the value applied is recorded, so a setting left on doesn't reset every restart). The reset file is removed
   first; one that can't be removed resets nothing. `operator reset` works in both editions, without the PIN.
4. **Home defaults in the packages.** The unit, image and compose file start a home node in first-run mode with the
   relay role on.
   *Done:* the Debian unit (first-run mode, the PIN in `StateDirectory=pp-node-pin`, the page on the LAN, a Pi
   boot partition's `pp-node-reset` moved in; pp-node-plus's relay role on) starts at install; the compose file gets a
   second named volume for the PIN. The image keeps a server's defaults and only makes the PIN's folder: a seed
   without a PIN fails its start (HN003's detail). Without a status token, a first-run node's status port answers
   home clients only. In a container with only container-network addresses, the page and the log say to give it the
   host's network while it isn't reachable for a reason a bridge gives (the mesh's `no_router_protocol` or
   `forward_unverified`, or none given; not a carrier or double NAT), and refuse clients from container networks (a
   heuristic, node-side: the mesh has no bridge reason of its own).
5. **The claim (after the core minor).** The claim code on the page, the secret's life (once, 30 minutes, memory
   only), `claim_request` and `claim`, and the page showing the owner afterwards.
   *Done:* `src/relay/RelayClaim.h`. While the relay role runs without a certificate, the relay answers
   `claim_request` (its request card, as `pp-node operator request` writes it) and the signed `claim` (CLAIM.md's
   domain, for the node's PeerId): unclaimed, then the secret (compared in constant time), then a
   certificate that reads, names this relay's signing key and names the claiming account as its owner. It installs
   the certificate, spends the secret and answers the relay id and the node's link; `relay_identity` shows the new
   certificate at once, and the node restarts its services to serve as that relay. Refusals: `already_claimed`,
   `invalid_claim_secret`, `invalid_claim_certificate`, and `busy` past 30 claim calls a minute. The code lists the
   node's private IPv4 addresses first (it is read on the home network), then its verified ones; the link answered
   lists the verified ones first. Between a claim and the restart (a fraction of a second), the relay's other calls
   answer `busy` with `retry_after_s`. The running page
   shows the claim code (renewed when the page is opened past its 30 minutes) or, once claimed, the owner as
   `account:abcdef…uvwxyz`. The code is drawn as a QR (its QR form: fewer addresses, pp-cpp-third-party's
   qrcodegen) above its text form to copy.

**hn3, the owner's status** (built, one pull request; HN006):

- **Up:** since when (Unix ms in `/status`, "Running for 3 hours, since … UTC" on the page), the version, and whether
  an update is due: a relay answered 426 (`NodeUpgradeNotice` says why, `Due()`; since hn6 the node reads no
  client-compat floor of its own, HN011).
- **Reachable:** HN008's words (hn5 step 6), between Up and In use.
- **In use:** accounts registered at the relay (the owner included), messages the mailbox holds, calls relayed now,
  calls relayed and call media relayed since 00:00 UTC (the mesh's sessions started and relayed bytes since start,
  each made a day's count by `NodeDayCount`; the sessions count came with mesh v14.3.0). Each is left out while it
  can't be read, never shown as zero.
- **Payment** (relay-payment § 4): on a relay with an owner, the price to friends, its network, and whether the node
  can count payments there now, with the watcher's reason when not.
- *Done:* `src/app/NodeOwnerStatus.h` (the words and the keys; `OwnerStatusSource` in `main.cpp` reads the services
  and the mesh off the io lane, as `/metrics` does); `RelayService::CountRegistrations` and `Payment`; the page
  shows it while the node runs; `/status` carries the same keys (docs/BUILD.md).
- **Over Amp** (pp-specs contracts/relay/OWNER_STATUS.md, FL016): the owner's app reads the same status from the
  relay with the signed, owner-only `owner-status` (data, no sentences: `update_due` is whether one is due, the reach
  is HN008's answer and the mesh's path), and its registrations with `owner-members` (100 to a page: standing,
  `revoked_why`, dates, and on a priced relay each member's payment status; no nicknames, addresses or traffic).
  Any other caller is `owner_only` (403), as is `invite-revoke` from anyone but the owner. `offer-set` and `end-set`
  carry a record that signs itself, so no caller is refused there: they answer `invalid_request` as before.
  *Done:* `OwnerStatusAnswer` (NodeOwnerStatus.h), `RelayService::AddOwnerCall` and `OwnerMembersAnswer`; the call
  reads the services with a bounded wait, so a claim's restart leaves their part out rather than holding a worker.
  Since pp-cpp-core v7.13.0 the calls sign core's bytes (pp-specs v1.9.0's vectors pass) and both answers read back
  through core's readers unchanged.

**hn5, step by step** (built, one pull request):

1. **The mesh with the relayed rung.** pp-cpp-mesh v14.2.0 and pp-cpp-mesh-types v2.6.0 (home-reach minor B). A
   serving node that finds neither direct nor mapped parks on two relays from its hop policy and renews them; its
   verdict is `relayed` and names them (the ops JSON's `relays`), else `unreachable` with `no_public_node`; its DHT
   record names them. *Done:* the pins; and (2026-12-18) the node wires the mesh's reach (`MeshConnectivity`, owned
   beside the mesh host) with a hop policy of its seeds (`NodeHopPolicy`: each a seed, a rendezvous and an
   introducer, pushed again every 5 s). Before that nothing parked: the mesh parks a serving node only through the
   reach its owner wires, and the climb said `unreachable`. Found by the node lab's store scenario
   (projects/store step 8), with a node behind a symmetric NAT. The same run found the mesh's dial-back answered over
   the link to the seed (so such a node was told `direct`); pp-cpp-mesh v14.4.0 dials back from a socket of its own,
   pinned with the store. Now N9's K is `relayed` through its seed. 11.1.0 has neither fix. pp-cpp-mesh v14.4.1
   (pinned 2026-12-19): a node judged direct or mapped is no longer parked again each time a seed's link reconnects
   (seen on a home node: a seed's link came back every minute, and each time the node parked on two seeds).
2. **Its relays in the directory row.** pp-cpp-core v7.7.0 (`RegistrationPublishOpts::relays`: `relays`, and
   `multiaddrs` even when empty). The node sends both lists (`MeshListingFor`): its configured addresses, else the
   public ones it advertises, and `MeshHost::AdvertisedRelays()`. A node with relays and no address claims no serving
   capability (`MeshNodePublishOpts`). It publishes again when either list changes, at most once a minute; with
   neither, nothing. `mesh_publish` keeps its default (on with configured addresses). *Done.*
3. **The relays in the node's link and claim code** (pp-specs LINK.md's `relays`, CLAIM.md). The claim code and the
   link answered to the claim name `MeshHost::AdvertisedRelays()` (best first; the QR form 2); `operator link` takes
   `--relay <PeerId>` for a node stopped. *Done.*
4. **The ladder turned on.** The mesh climbs on its own schedule (`start_reachability_probe`: every 30 min, sooner to
   renew a mapping, on network changes; the relayed rung parks only then), with router mapping (`router_mapping`:
   PCP, NAT-PMP, UPnP-IGD, tried only when the node is not reached at its own address, so a server with a public
   address maps nothing). No switch: a mapping is deleted on stop. The node's own 60 s probe is gone; `--status` waits
   for the mesh's climb. *Done.*
5. **No media relay on the relayed rung (HN007).** Every 5 s the run loop reads the verdict; while it is `relayed` the
   media relay takes no new sessions (`SetMediaRelayServeInbound(false)`, `MediaRelayServesOn`), and serves as
   configured again on any other path. *Done.*
6. **The three answers on the page and in the status (HN008).** `ReachWordsFor` (NodeReach) turns the verdict's path
   and reason into "Reachable directly." (direct, mapped), "Reachable through a public node." (relayed) or "Not
   reachable.", the reason in a sentence and one thing to try; the page shows them, `/status` has them as `reach`.
   *Done.*

**hn6, step by step** (built, one pull request; HN009–HN011):

1. **The two settings.** `node.helpers` / `PP_NODE_HELPERS` and `node.listed` / `PP_NODE_LISTED` (`NodeOutward`), the
   old names read when the new ones are not set (a WARNING when both are), listed off with the DHT on refused at the
   start. *Done.*
2. **The helpers are what the mesh is told.** The configured seeds, the hop policy (`NodeHopPolicy` keeps the
   configured seeds only: no parking on a node only the directory listed) and the query peers (`StartOrgSeedServices`
   with the helpers' keys and `derive_query_peers_when_empty` off). *Done.*
3. **No daily client-compat read (HN011).** `NodeCompatFloor` is gone; a relay's `426` holds its calls for 24 hours,
   then once a day; a successful publish clears it. Not listed: no row, no heartbeat. *Done.*
4. **Reach checked by evidence.** The store's `reach_checked_at` is the mesh's `evidence_at_ms` (0: none), never a
   climb's time. *Done.*
5. **What the node says (HN010).** `NodeParties`: the kind line from the two settings and the parties the node opens;
   one row per helper (contacted or not), the directory, the router, each payment network, the ledger role's peers,
   the apps of the people it serves (a count), and the ten most frequent callers and peers. On the page under its
   reach and in "Who this node talks to"; in `/status` as `helpers`, `listed`, `kind`, `parties`; from a shell as
   `pp-node operator status`. The reach words add "Not known yet" (no helper, nobody came in), a configured address's
   basis ("last reached from outside at …"), and the router's port (mapped, checked or not). A mapping nobody
   verified is a hint in the owner's link and claim code, after what was verified, and in no row or record. *Done.*

What exists that the phases build on:

- **Packages (hn1):** both editions for amd64 and arm64, built in the Debian 12 builder (`PP_NODE_BUILDER=debian12`
  `scripts/platform/pp_node_package_linux.sh`, `.github/workflows/release.yml`): tarballs, Debian packages and one
  image manifest per edition on `debian:12-slim`; `packaging/pp-node/docker-compose.home.yml` runs pp-node-plus with
  the host's network. A new Debian install is not started until its PIN is set (first-run mode is hn2's). CI's
  `node-editions` builds and checks it all on both architectures.
- **Start:** the PIN from `--pin` or `PP_PIN`; the identity is created at the first start (`NodeBootstrap`).
- **Certifying:** `pp-node operator request | install | self-certify | link` from a shell (NR012).
- **Status:** `/healthz`, `/status`, `/metrics` on `127.0.0.1:18518`, with an optional bearer token
  (pp-cpp-core's `StatusHttpServer`, with the node's answers in `NodeStatus`; pp-specs BA014).
- **Reachability:** the mesh's climb (hn5 step 4): dial-back, router mapping (PCP, NAT-PMP, UPnP-IGD), the relayed
  rung.
