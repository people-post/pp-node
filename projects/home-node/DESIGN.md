# A node at home — design

**Status:** Accepted (Hongwei, 2026-12-15; HN001–HN008, [DECISIONS.md](DECISIONS.md); HN009–HN011, § 8, 2026-12-19).
What is built: [CURRENT_STATE.md](CURRENT_STATE.md); order in [PHASES.md](PHASES.md).  
**Date:** 2026-12-15  
**Builds on:** pp-specs [first-loop](https://github.com/people-post/pp-specs/blob/main/programs/first-loop/README.md)
(FL007: done means people who are not experts, on home networks, without a shell; FL008: a home node becomes
reachable by itself); [node-relay](../node-relay/DECISIONS.md) NR008 (admission by invite), NR011 (ownership proven
both ways; the operator key apart from the owner's account key), NR012 (certifying from the shell; the operator key
off the machine); pp-cpp-mesh's home-reach project (HR001–HR007) for how a home node becomes reachable.

This project is pp-node's part of the first loop's step 1, "the owner runs a node" (phase fl2, and pp-node's half of
fl3). It ends when a person who is not an expert gets a node going at home and can see that it works, without a shell.

---

## 1. Where a person started (before hn1)

The path this project replaces. Every step below needs a shell, and most need to know what the step is for (hn1 has
since replaced step 1 with § 3's packages):

1. **Get it.** A Linux amd64 tarball (binary, config example, systemd unit) or the amd64 container image. Both are built
   on Ubuntu 24.04 and need a newer glibc and libstdc++ than Debian 12 has, so they don't run on it or on Raspberry Pi
   OS based on it. There is no
   arm64 build: a Pi owner builds from source, with GCC 12 workarounds.
2. **Configure it.** An env file or config JSON with the PIN (`PP_PIN`), the data folder, the UDP port and its bind
   capability.
3. **Certify it** (pp-node-plus). `pp-node operator self-certify --operator-key <file> --owner account:…`, which means
   copying the account id out of the app and keeping a key file off the machine (NR012).
4. **Get its link.** `pp-node operator link --addr <public multiaddr>`, which means knowing the node's public address.
5. **See that it works.** `curl http://127.0.0.1:18518/status` on the box itself.

## 2. Where a person should start

1. **Get it** in a form their home box can take without a shell (§ 3).
2. **Open the node's page** in a browser on the home network. It asks for a PIN and shows the node's state.
3. **Scan the claim code** with the app. The app becomes the node's owner and certifier; no account id is typed and
   no key file is handled (§ 5).
4. **Read the node's page** at any time: up, reachable, in use (§ 6). Reachability itself is fl3's (§ 7).

## 3. Getting it (HN001, HN002)

**Packages.** Each release adds `linux-arm64` beside `linux-amd64`, as a tarball, a Debian package and a container
image (one manifest for both architectures).

**One baseline: Debian 12.** Both architectures are built in a `debian:12` container, so they run on Debian 12,
Raspberry Pi OS based on it, and everything newer (Ubuntu 24.04, Debian 13). Today's binaries need glibc 2.38 and
`GLIBCXX_3.4.32`; Debian 12 has 2.36 and 3.4.30. Its GCC 12 raises false positives in bundled code that the libraries turn into
errors. A release build therefore keeps warnings as warnings (`PP_WARNINGS_AS_ERRORS=OFF` and the libraries' own
switches); CI's own builds keep them as errors on its compilers. That replaces today's hand-written flags. The arm64
build runs on GitHub's hosted arm64 runner, not under emulation.

**The Debian package** installs the binary, a `pp-node` system user, the data folder, the systemd unit and the UDP
buffer settings (`99-pp-node-udp.conf`), and starts the node in **first-run mode** (§ 4). Upgrading it keeps the data
folder and the settings.

**Without a shell (HN002).** A package still has to be put on a box. For a person who has never used a shell, two ways
exist, and each must also keep the node up to date. A node too old for the relay's version floor is refused, and an
owner without a shell needs a way forward from there.

- **A home server that runs containers from its own screens** (a NAS's container manager). The person enters the
  image name there, with the host's network (Docker's `--network host`; the compose file and the instructions set it).
  On a bridge network the router protocols would reach the bridge, not the router, and the first-run page would sit on
  the bridge's address, not the home network's (pp-cpp-mesh #71, Containers). Updating is that screen's own "update",
  which pulls the new image and keeps the data volume, so the identity and the node's data stay. No OS image and no update channel of ours are needed. It reaches only people
  who have such a box and know that screen.
- **A ready Raspberry Pi image:** Raspberry Pi OS Lite with the package installed, written to an SD card with Raspberry
  Pi Imager (a desktop app, no shell). The image must then carry pp-node's updates too. Re-flashing is no way forward:
  it rewrites the whole card, so the node's identity and data go, and friends register again. The image would therefore
  add pp-node's own signed APT source, and the OS's automatic updates would install new pp-node versions as they
  install security fixes. That makes automatic node updates part of this loop (the program's README leaves them out),
  and adds an APT repository and its signing key to what we keep, on top of building an OS image per release.

**The proposal (HN002):** the container path first, with the page saying what to press when an update is due. The Pi
image, with its update channel, is decided after the loop has been walked once. Until then, the loop's person is one who
has a home server with container screens. **This is the decision to bring back**: "without a shell" for a person with no
such box forces an OS image and an update channel of our own.

## 4. The first run (HN003, HN004)

A node with no identity starts in **first-run mode**. It doesn't join the mesh yet. It serves one page on the home
network, at `http://<host>.local:18518/` (the box's name by mDNS, or its address), using the existing status server
bound to the LAN.

1. **Set a PIN.** Twice, at least six digits. The node creates its identity and its vault with it.
2. **Keep the PIN for restarts (HN004).** A node at home must come back after a power cut with nobody at it. So the PIN
   is kept in the service's settings, readable only by root and the service, as it is on hand-built nodes today. Said
   plainly on the page: the PIN protects a copy of the data folder (a backup, a removed SD card without the system
   partition), not a running box. The alternative, a node that stays locked after each restart until its owner unlocks
   it, is rejected: a node that is down until someone notices serves nobody.
3. **Check reachability.** The existing probe (dial-back from public nodes) runs and the page says what it found:
   reachable directly, or not reachable yet. Before fl3, "not reachable" comes with the plain reason and what fl3 will
   do about it; the node still works for its owner's own devices on the home network.
4. **Show the claim code** as a QR code and as text (§ 5).

**The first-run window.** The page answers only on the home network, which is the trust of the first run: whoever opens
it first sets the PIN and sees the claim code. So anyone on that network during the window could become the owner. That
is acceptable at home if a wrong claim is visible and can be undone:

- **Bounded.** The claim secret works once, and only for 30 minutes or until the node restarts; then the page shows a new
  one.
- **Visible.** After the claim the page shows which account owns the node: the start and end of its account id, as the
  app shows its own, to compare. It shows no secret, and changing anything needs the PIN.
- **Undone without a shell (reset).** A wrong claimer also set the PIN, so a reset can't ask for it; it asks for the
  box instead. On the Pi image: a file named `pp-node-reset` put on the SD card's boot partition, which any computer can
  open. On the container path: the reset setting in the home server's container screen. From a shell:
  `pp-node operator reset`. At its next start the node moves its identity and data aside into a dated folder (kept, not
  deleted) and starts in first-run mode, with a new identity and a new link. Friends registered with the old node
  register again.

## 5. Claimed by the owner's app (HN005)

NR011 wants the relay's certificate to name its owner, signed by an operator key apart from the owner's account key.
NR012 wants that key off the machine. From a shell, the operator keeps a key file. Without one, the **owner's app is the
operator**: it holds the operator key, as the app already holds the account's other keys, and signs the certificate.

1. The first-run page shows a **claim code**: the node's link (`pp-relay-v1:`, its PeerId and addresses) with a
   one-time **claim secret**, as a QR code and as text.
2. The app scans it, asks the node for its request card over Amp (as `pp-node operator request` makes today), makes an
   operator key the first time, and signs a certificate naming its account as owner.
3. The app sends the certificate with the claim secret (a new `claim` op in the relay protocol). The node checks it as
   `install` does (NR012), checks the secret, installs it, and **spends the secret**: a node is claimed once. From then
   on the owner registers without an invite and invites friends (NR008), as today.
4. Moving a node to a new owner, or recovering one whose owner lost the app, is `pp-node operator` from a shell, or the
   reset to first-run mode (§ 4).

The claim op, the claim code's form and the app's side are shared, so they need a contract in pp-specs and the app's
work in fl1: **this is the second decision to bring back.** The node's side is this project's.

The alternative, typing the account id into the node's page while the node keeps an operator key of its own, is
rejected: copying an account id is the kind of step the loop removes, and an operator key on the box is what NR012
rejected.

## 6. The owner's status (HN006)

The same page, after the claim, says in words:

- **Up:** since when, its version, whether an update is due (the existing upgrade notice).
- **Reachable:** directly, through a public node (after fl3), or not, with the reason and what to try.
- **In use:** the accounts registered (the owner and friends), messages held, calls relayed today.

It reads only what the node already keeps: the status snapshot, the relay's registrations, the metrics. Nothing in it
is a secret, and changing anything (the PIN, draining, a reset) needs the PIN. The app showing the same status over Amp
is a later step; it would be a read-only `status` op for the owner, and it is not in this loop.

## 7. Reachable at home: pp-node's part of fl3 (HN007, HN008)

How a home node becomes reachable is pp-cpp-mesh's home-reach project (HR001–HR007): a ladder of direct, mapped (PCP,
NAT-PMP, UPnP-IGD), relayed (reservations on two reachable nodes) and unreachable, ending in one verdict with a reason.
pp-node decides what to turn on, what it serves on each rung, and what its owner reads:

- **Turned on for home nodes:** pp-node builds with the mesh's router protocols, climbs the ladder (today it only
  probes, without mapping), and gives the default list of public nodes for the relayed rung: the organisation's seeds,
  as for bootstrap. Any reachable node that admits strangers can hold a home node's reservation, and the owner can name
  others: a default, not a dependency (FL008).
- **What goes through a relay (HN007):** on the relayed rung, registration, the mailbox and relay calls go through the
  relay: they are small and request-and-answer. **Calls** go direct when the punch through the relay succeeds. When it
  doesn't, a call through the home node would cross the relay twice. A relayed home node therefore offers no media
  relay, and its calls take the path calls already take.
- **The link carries the relays.** The app finds a home node by its link first. A relayed node's link names its relays
  beside its addresses, so a new app can dial it before any directory lookup; its addresses also change when the home's
  address does, so the app falls back to the node's DHT record (HR005) by PeerId, where the node publishes one (only
  with the DHT on, HN009; it is off by default). The link's form is a pp-specs
  contract, changed with this phase.
- **The owner's words (HN008):** the page and the status give three answers. "Reachable directly" covers the direct
  and mapped rungs, "reachable through a public node" the relayed rung, and "not reachable" the last. Each comes with the
  verdict's reason in a sentence and one thing to try.

**A stated limit (HR007):** apps released before the relay names don't read them. They still reach a relayed home node
when it is parked on a relay they already walk (the seeds, their connected relays, circuit relays from the directory and
the DHT), which the organisation's seeds as the default list makes likely. Otherwise they get a coded failure after about
14 s, never a hang. The loop needs new apps anyway (fl1's screens).

## 8. Who the node talks to (HN009–HN011)

pp-specs node-services [NS018](https://github.com/people-post/pp-specs/blob/main/programs/node-services/DECISIONS.md)
(accepted as a direction, 2026-12-19): a node contacts only who contacts it and the parties its operator named, each
for a named purpose, and a host asks a node only for what it offers. This section is pp-node's side: the two
settings, the page's words, the list of parties, and what the mesh must give for them.

### The two settings (HN009)

| Setting | Config | Environment | Not set | Empty / off |
|---|---|---|---|---|
| Helpers | `node.helpers`: ADP multiaddrs with `/p2p/` | `PP_NODE_HELPERS`: comma-separated, or `none` | The build's default list (on a production build, the organisation's seeds, pp-cpp-core's list) | `[]` / `none`: no helpers |
| Listed | `node.listed`: `true` / `false` | `PP_NODE_LISTED`: the usual bool forms | Today's rule: listed when the node has configured addresses (`mesh.advertise_multiaddrs`) | Not listed |

- **Helpers are what the mesh is told.** pp-node gives the mesh the helpers as its configured seeds, its hop policy
  (`NodeHopPolicy` of the helpers, not of `MeshHost::EffectiveSeeds`) and the DHT's and directory's query peers
  (`ConfigureAmpDht` and `ConfigureAmpDirectory` with the helpers' keys, so the mesh derives none from the directory's
  rows). No switch is needed: with the DHT off, the mesh's DHT client does nothing in the background (its warm-up,
  publish and refresh run only while taking part), the mesh runs no directory refresh of its own, directory rows are
  registered but not dialled, and the reach probe, seed warm-up and parking use only the configured seeds and the hop
  policy. What remains is keepalives on links that exist, the home network's own discovery where on, and lookups and
  dials when the node has someone to dial. No helpers: nothing is parked, probed or looked up in the background, and
  the router mapping runs once the mesh can climb without a seed (mesh item 3 below; NS018 item 8).
- **Listed is what the directory is told.** Listed: the node publishes its row at start, when its addresses or relays
  change and every 12 hours; its heartbeat every 5 minutes where `mesh.mesh_heartbeat` is on (an organisation's fleet
  setting); a DHT record where `capabilities.dht` is on. Not listed: no row and no heartbeat, and no relay identity
  or client-compat is read, as nothing is signed for the directory. Its owner and the people it serves find it from
  what they hold: the link (addresses and relays) and the card's `amp_relays` address hints. It is not announced,
  but it is not secret: whoever can read the card of someone it serves can read its address there.
- **Listed and the DHT.** `node.listed` explicitly off with `capabilities.dht` explicitly on is an ask the node
  cannot meet (its DHT record would list it): the start is refused, with one ERROR naming both settings, as for any
  explicit ask the node cannot serve. Listed not set, so off by today's rule, with the DHT on keeps working as it does
  today. Circuit relay is allowed when not listed: a node that is not listed can still be someone's named helper.
- **The old names.** With the new names not set, `mesh.bootstrap_peers` / `PP_NODE_BOOTSTRAP_PEERS` are the helpers (a
  non-empty list replaces the default, an empty one keeps it, as today) and `mesh.mesh_publish` /
  `PP_NODE_MESH_PUBLISH` is listed. Both names set: the new one is used, and the start logs a WARNING naming both.
- **The status says where each came from:** `helpers: {source: "default" | "set" | "none", nodes: [...]}`,
  `listed: {value, source: "default" | "set"}`.

### The page's words (HN010)

Under **Reachable**, a line for the node's kind: what the two settings decide. Beneath it, the list of who the node
talks to is the truth; where the kind line says what the node does on its own, it is built from that list's parties
the node opens, not from the settings.

- **Listed, with helpers** (both as today): "Anyone can find this node in the directory. It uses public nodes
  (the organisation's, the default) to check that it can be reached, and to stay reachable through them when it
  can't be dialled." With helpers set: "… It uses the public nodes you named …".
- **Not listed, with helpers:** "This node is not in the directory and announces itself to nobody. The people it
  serves find it from their link or card, and anyone who can read the card of someone it serves can read its address
  there. It uses public nodes (…) to check that it can be reached, and to stay reachable through them when it can't
  be dialled."
- **Listed, no helpers:** "Anyone can find this node in the directory. It uses no public node: it can be reached only
  at its own address."
- **Private (neither):** "It is not listed and uses no public node." Then, from the parties the node opens: "It
  contacts nobody on its own apart from your router." or "It contacts nobody on its own except <the payment network
  …, the ledger network …>, which you named." Then: "It gives up: being reached behind a router without a forward
  or a mapping; being found again when its address changes, unless it has a name that stays; being found in the
  directory by people it doesn't serve; and a second check on its reach from outside. It is not secret: anyone who
  can read the card of someone it serves can read its address there."
- **A mapped port:** "Your router keeps port <port> open for this node (<UPnP, NAT-PMP or PCP, the one it used>).
  Anyone on the internet can try that port; the node answers only its own protocol."
- **Reach without helpers** (HN008's answers, one more case): "Not known yet: nobody has reached this node from
  outside your network since <time>. Try: open the app from a phone off your Wi-Fi."
- **A configured address, no helpers.** HR008 already trusts an operator's configured address
  (`mesh.advertise_multiaddrs`), so such a node reports reachable directly by configuration, in its verdict and its
  row. The page: "Reachable directly, at the address you configured. No public node checks it; last reached from
  outside at <time>." or "… not reached from outside yet." The store's `reach` is `direct`, and its
  `reach_checked_at` is the time of the last **evidence** from outside: a helper's probe that passed, or a direct link
  someone outside opened unasked (mesh item 1); 0 when there has been none. Never the time a setting was read: that
  would make "checked within the hour" always true for a configured address. So a configured node with helpers is as
  today, and one without helpers qualifies for a file sent to it alone only while outsiders really reach it (a sender
  putting the bytes from outside the home is itself that evidence; one on the home network is not, and that file gets
  its second copy). No field is added to the store's contract (frozen by its vectors); the operator reads the basis on
  the page. **Known limit:** until mesh item 1 exists, a node without helpers has no evidence and never qualifies.

### Who this node talks to (HN010)

The page's section, `/status`'s `parties`, and `pp-node operator status`. One row per party, the last 24 hours, the
mesh's and the node's own calls together:

| Party | For | Opened by | Example of the page's line |
|---|---|---|---|
| Each helper | lookups, the reach check, parking | the node, on need | "public node 203.0.113.10 (the organisation's): parked here since 09:12; checked reach at 08:40" |
| The directory | the row, the heartbeat | the node | "directory at <host>: lists this node; renewed every 12 hours and when its addresses change" |
| The router | the port mapping | the node | "your router: keeps port 4001 open (NAT-PMP), renewed every 30 minutes" |
| Each payment network | reading payments to the node | the node, when one is due | "payment network <name>: read 3 times today" |
| The ledger role's peers | the role the operator turned on | both | "ledger network <name>: 6 peers" |
| A node that contacts it on a schedule | what it asked for | them | "public node 203.0.113.20: contacted this node 1,440 times today, for the DHT (not offered here)" |
| The people it serves | its services | them | "3 accounts' apps" (a count; who they are is the relay's, not this list's) |

`parties` in `/status` is the same rows as JSON: `kind` (`helper`, `directory`, `router`, `payment_network`, `ledger`,
`caller`, `accounts`), `who` (an address, a PeerId, a host), `for`, `opened_by` (`node` or `them`), `count_today`,
`last_ms`, and `note` (the page's words). Callers are the peers that opened links to the node more than once in the
period and are not accounts it serves; the list shows the ten most frequent and how many others.

### Mesh items (for pp-cpp-mesh, beyond v14.5.0)

Settled with pp-cpp-mesh (2026-12-19). A node needs no helpers-only switch and no change to lookups: what pp-node passes
(above) already confines the background to the helpers.

1. **The reach answer from links seen.** A direct link the remote opened unasked is proof of reach; what counts as
   one is the mesh's to say. It needs tracking the mesh does not keep today: per inbound direct link, whether the
   remote sent the first handshake to a socket that had sent nothing to that remote address within the NAT's flow
   window, which takes a per-socket memory of recent outbound remote endpoints; relayed (circuit) and punched
   (introducer-coordinated) links are excluded, and so are remotes inside the home network. One seen in the period:
   direct, with no probe. None: a probe from a helper, as today; no helpers and no configured address: a verdict of
   its own (`unknown`, reason `no_inbound_seen`), not `unreachable`.
2. **The parties snapshot.** For the status list: the peers the host contacted or was contacted by in the last 24 hours,
   each with its PeerId and address, who opened the link, why (lookup, reach probe, parking, or the protocols the peer
   opened), a count and the last time, and whether it is a configured seed. Bounded, most frequent first.
3. **A climb with no helper.** Today a climb with no configured seed stops at once (`unknown`, a seed-dial error, no
   verdict classified), and maps nothing, since the mapped round runs only after a seed dial succeeds; HR008's trust in
   a configured address is applied only when a seed's dial-back is classified. Wanted: map the router anyway; with a
   configured address, report direct by configuration, with the time of the last evidence from outside (item 1's
   answer, 0 when none) beside it, never the climb's time. A mapping nobody verified is shown on the page as mapped
   and not checked, given to the people the node serves in the owner's link and claim code as a hint they try among
   others, and put in no row and no record (HR002 still advertises only what was verified). The first outsider who
   gets in through it is its evidence, by item 1.
4. **An explicit "no query peers".** Empty `query_peer_keys` means "derive them", the same trap as the empty bootstrap
   list: a node with no helpers would, on a lookup it needs, ask any row offering the DHT. The mesh takes an explicit
   empty set (its API is the mesh's to shape), so a node without helpers asks nobody it did not name, and a lookup it
   cannot make fails with a reason it can show. A guard in pp-node alone would leave the derivation reachable from
   any other path.

Known limit until the climb holds its own link (the mesh's "not yet"): before the first verdict, a reconnect to a seed
still parks, because the climb needs a live seed link. "A node reached directly never parks" is fully true only then.

pp-node's own items, in phase hn6 below: the two settings and the old names; the helpers as the configured seeds, the
hop policy and the query peers; listed off (no publish, heartbeat, relay identity or client-compat reads; the DHT
ask refused); HN011's `426` rule in place of the daily read; the store's `reach_checked_at` from the mesh's time of
evidence, not its climb's; the page's words; `parties`; `pp-node operator status`; CONFIGURATION and hosting docs.

### What a released node's operator sees at upgrade

Nothing set: the same helpers (the organisation's seeds, now shown as the default), the same listed rule, the same
services. Less traffic: no re-park while reached directly (pp-cpp-mesh v14.4.1), no daily client-compat read, the
reach probe skipped while inbound links show reach, lookups only when there is someone to dial, and, once the seeds
run pp-cpp-mesh v14.5.0, no seed dialling a home node for the DHT it doesn't offer. One change of choice: the node
parks only on its helpers, where before it could pick any node the directory listed with an address. New: the page's
kind line and "Who this node talks to", `parties` in `/status`, and `pp-node operator status`. An operator who set
`PP_NODE_BOOTSTRAP_PEERS` or `PP_NODE_MESH_PUBLISH` gets the same behaviour under the old names.

## 9. Not in this project

Installers for macOS and Windows; automatic updates of pp-node (the container path updates from its own screen; the Pi
image would bring them with it, HN002); the status in the app; moving a node to another owner without a shell; payment
(fl4).
