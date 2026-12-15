# A node at home — design

**Status:** Accepted (Hongwei, 2026-12-15; HN001–HN008, [DECISIONS.md](DECISIONS.md)). Nothing in this project is
built yet
([CURRENT_STATE.md](CURRENT_STATE.md)); order in [PHASES.md](PHASES.md).  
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
  address does, so the app falls back to the node's DHT record (HR005) by PeerId. The link's form is a pp-specs
  contract, changed with this phase.
- **The owner's words (HN008):** the page and the status give three answers. "Reachable directly" covers the direct
  and mapped rungs, "reachable through a public node" the relayed rung, and "not reachable" the last. Each comes with the
  verdict's reason in a sentence and one thing to try.

**A stated limit (HR007):** apps released before the relay names don't read them. They still reach a relayed home node
when it is parked on a relay they already walk (the seeds, their connected relays, circuit relays from the directory and
the DHT), which the organisation's seeds as the default list makes likely. Otherwise they get a coded failure after about
14 s, never a hang. The loop needs new apps anyway (fl1's screens).

## 8. Not in this project

Installers for macOS and Windows; automatic updates of pp-node (the container path updates from its own screen; the Pi
image would bring them with it, HN002); the status in the app; moving a node to another owner without a shell; payment
(fl4).
