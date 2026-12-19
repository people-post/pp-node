# A node at home — decisions

Rationale for [DESIGN.md](DESIGN.md). An entry is **Accepted** when Hongwei agreed it, **Proposed** while it waits for
him.

## HN001 — arm64 beside amd64, both on a Debian 12 baseline

**Date:** 2026-12-15  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** Every release ships `linux-arm64` beside `linux-amd64`: tarball, Debian package and one container
manifest. Both are built in `debian:12` (arm64 on a hosted arm64 runner), with warnings kept as warnings in the release
build. CI's own builds keep them as errors.  
**Rationale:** The small boxes people keep at home are mostly arm64, and many still run Debian 12 or a Raspberry Pi OS
based on it. Today's binaries need a newer glibc and libstdc++ than that. Building on the oldest system we support runs
everywhere newer. GCC 12's false positives in bundled code then stop being a hand-written workaround.  
**Alternatives rejected:** building on Ubuntu 24.04 (Debian 12 can't run it); a static binary (glibc's resolver and
`dlopen` don't link statically, and the image is still needed); emulated arm64 builds (hours per release).

## HN002 — Without a shell: the container path first, the Pi image after the loop is walked

**Date:** 2026-12-15  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** For a person without a shell, the first way is a home server that runs containers from its own screens:
the person enters the image name with the host's network (a bridge network hides the router and the home network
from the node), and that screen's "update" pulls a new image and keeps the data volume. A ready
Raspberry Pi image is decided after the loop has been walked once.  
**Rationale:** FL007 asks for a person who isn't an expert and has no shell. Installing a package on a headless box
takes a shell, so a shell-free path is either a box with its own container screens or an OS image of ours. Either must
also keep the node current, or the version floor ends the owner at "refused". The container path updates by its own
screen and keeps the identity. An image can't be re-flashed without losing the node's identity and data (the whole card
is rewritten), so it would need pp-node's own signed APT source and automatic updates. That is an update channel and a
signing key to keep, on top of an OS image per release, and automatic updates the program leaves out.  
**Cost:** until the image, the loop's person is one who has a home server with container screens.  
**Alternatives:** the Pi image now, with the APT source and automatic pp-node updates (reaches a person with a Pi and
nothing else; the heaviest piece of the loop); a desktop app on the person's computer (macOS and Windows are outside the
loop, and a laptop isn't on all day).

## HN003 — A node without an identity starts in first-run mode, with a page on the home network

**Date:** 2026-12-15  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** With no identity in its data folder, the node doesn't join the mesh. It serves a setup page on the home
network from its status server: set a PIN, check reachability, show the claim code. Whoever opens the page first sets
the PIN. The claim secret works once, for 30 minutes or until a restart. After the claim the page shows which account
owns the node (the start and end of its id) and no secret, and changes need the PIN. A wrong claim is undone by a reset
that asks for the box, not the PIN: a file on the Pi image's boot partition, the reset setting in a container screen, or
`pp-node operator reset`. The node moves its identity and data aside and starts in first-run mode with a new identity.  
**Rationale:** A browser is the one screen every person has, and a headless box has no other. The home network is the
trust boundary that a person's other home devices already use for their first setup. Anyone on it during the window
could claim the node, so the window is short, a claim is shown, and a reset undoes it without a shell.  
**Alternatives rejected:** a setup code printed where only the owner sees it (a headless box has no screen); setup from
the app over the LAN (more app work in fl1, and the node still needs a status page for an owner without the app open).

**Detail (hn2, 2026-12-16):** first-run mode is a setting (`--first-run`, `PP_NODE_FIRST_RUN`) that the home packages
turn on, not the binary's default. This is the build's detail, agreed in design review; it is not a decision accepted
by Hongwei. HN003 is about the home install; a seed or a scripted server that lost its PIN fails its start loudly rather
than wait on a page. The page answers only clients on private addresses, for a Host that names a home host (against
a rebound name), takes only its own form (a token, and the browser's Origin when sent), and five wrong PINs a minute.
It is plain HTTP on the home network and says so: that is the first run's trust. The home compose file gives the
container the host's network; on a bridge the router and the home network are hidden from the node.

## HN004 — The PIN is kept for unattended restarts, and the page says what it protects

**Date:** 2026-12-15  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** The PIN set on the first-run page is kept in the service's settings, readable only by root and the
service, so the node starts again by itself after a restart. The page says that the PIN protects a copy of the data
folder, not a running box.  
**Rationale:** A home node must come back after a power cut. Hand-built nodes already keep the PIN this way; this makes
it the default and says honestly what it buys.  
**Alternatives rejected:** a node that stays locked after a restart until its owner unlocks it (down until someone
notices); no PIN at all for a home node (no protection for a copied data folder, and a second way to start a node).

**Detail (hn2, 2026-12-16):** where the PIN is kept, per install path. This is the build's detail, agreed in
design review; it is not a decision accepted by Hongwei. HN004's intent holds: the node comes back by itself, and the page
is honest about what the PIN protects.

- **Debian package (systemd):** in a state folder of its own beside the data folder, readable only by the service.
  A copy of the data folder holds no PIN.
- **Compose:** a second named volume for the PIN, the compose file's default. It survives a recreate.
- **A container screen that gives one volume:** in the data volume. There the page says plainly that the PIN does not
  protect a copy of the volume.
- **A lost PIN file with an identity present** (a volume restored without it): the page asks for the PIN once and
  keeps it again.

The page states which case holds, from where the PIN file is. In every case the PIN still gates changes on the page
(HN003); "protects a copy" is about the data at rest. A copy gives away the node's identity and its store, never the
owner's operator key or account key, which are in the app.

## HN005 — The owner's app claims the node and is its operator

**Date:** 2026-12-15  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** The first-run page shows a claim code: the node's link with a one-time claim secret. The owner's app
scans it, gets the node's request card, makes an operator key the first time, signs a certificate naming its account as
owner, and sends it with the secret in a `claim` op. The node checks it as `install` does (NR012), installs it and spends
the secret. A node is claimed once. Moving a node to another owner stays a shell task or a reset to first-run mode (HN003).  
**Builds on:** NR011 (ownership proven both ways; the operator key apart from the account key), NR012 (the request,
certificate and key files; the operator key off the machine).  
**Rationale:** It keeps both rules without asking a person to copy an account id or keep a key file. The app already
keeps keys and backs them up; one more, kept apart from the account key, fits there.  
**Alternatives rejected:** typing the account id into the node's page, with an operator key kept on the box (copying an
id is the kind of step the loop removes, and NR012 rejected the key on the machine); a self-signed relay with no
operator key (NR012 rejected it: a stolen node key could move clients to a thief).

## HN006 — The owner's status is the same page, in words

**Date:** 2026-12-15  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** After the claim, the node's page says whether the node is up (version, update due), reachable (directly,
through a public node, or not, with the reason) and in use (accounts registered, messages held, calls relayed today).
It reads only what the node already keeps. The same status in the app is a later step.  
**Rationale:** The owner needs to see that it works without `curl`. Everything on the page already exists in the status
snapshot, the relay's registrations and the metrics.

## HN007 — A node reachable only through a public node offers no media relay

**Date:** 2026-12-15  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** On the relayed rung (pp-cpp-mesh HR001), the home node keeps serving registration, the mailbox and relay
calls through its relays, and stops offering media relay. Calls go direct when the punch succeeds, and
otherwise take the path calls already take. The first loop's calls work as today (first-loop, 2026-12-15),
so this rule is off its path.  
**Rationale:** Relay calls are small and request-and-answer, which a circuit carries well. Call media through a home
node behind a circuit crosses the public node twice and puts a stream on a node that only lent its reach.  
**Alternatives rejected:** media through the circuit (the public node carries every call twice); no service at all
through a public node (most homes would then serve nothing).

## HN008 — Three plain answers about reach, each with a reason and one thing to try

**Date:** 2026-12-15  
**Status:** Accepted (Hongwei, 2026-12-15)  
**Decision:** The page and the status say "reachable directly", "reachable through a public node" or "not reachable".
"Directly" covers the mesh's direct and mapped paths, "through a public node" its relayed path (pp-cpp-mesh HR003). Each
answer comes with the verdict's reason in one sentence (no router protocol, mapping refused, double NAT, carrier NAT, no
public node admitted it, no probe answered) and one thing the owner can try.  
**Rationale:** FL008: the node says plainly when it can't be reached. A person can act on one sentence, not on a
reachability JSON.

## HN009 — Two settings, helpers and listed, each with one meaning

**Date:** 2026-12-19  
**Status:** Accepted (Hongwei, 2026-12-19; the direction is pp-specs node-services NS018)  
**Decision:** A node has two settings for what it does outward on its own, and everything it does outward derives
from them ([DESIGN § 8](DESIGN.md#8-who-the-node-talks-to-hn009hn011)).

- **Helpers** (`node.helpers`, `PP_NODE_HELPERS`): the public nodes the node may use to look others up, to have its
  reach checked from outside, and to park on when it cannot be dialled. Not set: the build's default list (the
  organisation's seeds, pp-cpp-core's list, on a production build), shown on the page as a default. Empty (`[]`, or
  `none` in the environment): none. Parking and lookups use the helpers only, never another node the directory
  listed.
- **Listed** (`node.listed`, `PP_NODE_LISTED`): whether the node publishes its directory row (and its heartbeat where
  that is on, and a DHT record where the DHT is on). Not set: today's rule (listed when the node has configured
  addresses). Explicitly off with the DHT explicitly on is an ask the node cannot meet (a DHT record lists the node):
  the start is refused, naming both settings. Not set, with the DHT on, works as it does today. Circuit relay stays
  allowed when not listed: a node that is not listed can still be someone's named helper.

Today's names are read as the new ones when those are not set: `mesh.bootstrap_peers` / `PP_NODE_BOOTSTRAP_PEERS` as
helpers (an empty list meant the default, and still does), `mesh.mesh_publish` / `PP_NODE_MESH_PUBLISH` as listed. They
are documented as the old names and removed in a major version. `mesh.mesh_heartbeat` stays: an organisation's fleet
setting, and it needs listed.  
**Rationale:** NS018: a default the operator cannot see is a dependency. Two settings cover the kinds of node people
run, and an operator chooses without knowing what parking, a probe or a query peer is. Mapping the old names keeps
every released node's behaviour at upgrade.  
**Alternatives rejected:** an empty `bootstrap_peers` meaning none (it has meant the default since release 1, and
compose files pass empty variables); one private mode (NS018); a switch per behaviour (NS018); turning the DHT off
with a warning when listed is off (it would change a released node whose listed is off by today's rule, and silently
drop an explicit ask).

## HN010 — The node says who it talks to, on the page and from a shell

**Date:** 2026-12-19  
**Status:** Accepted (Hongwei, 2026-12-19; NS018 item 7)  
**Decision:** The status lists every outside party the node contacted, or that contacted it on a schedule, in the
last 24 hours: who, for what, who opened it, how often, and when last. The page shows it as "Who this node talks
to", `/status` as `parties`, and `pp-node operator status` prints the page's words from a shell (it reads the running
node's status port). The page says what the node's kind gives up ([DESIGN § 8](DESIGN.md#8-who-the-node-talks-to-hn009hn011)),
and that a mapped port is open.  
**Rationale:** The choice in HN009 is only checkable if the node shows what it does. An operator without the app
needs a shell path (a server has no browser on it).  
**Alternatives rejected:** the list in the app only (a server's operator has no app); the mesh's link table as it is
(PeerIds and protocol ids are not words).

## HN011 — No separate read of the directory's client-compat; an update due rides the row's answer

**Date:** 2026-12-19  
**Status:** Accepted (Hongwei, 2026-12-19; NS018 item 5)  
**Decision:** The node stops reading the directory's `client-compat` once a day (`NodeCompatFloor`). It learns that
it is too old from the answer to a call it makes anyway: the row's publish or the heartbeat answered `426`. Then it
makes no further call to that directory for a day, says so once (the page's "update due" and one ERROR), and tries once
a day after. A node that is not listed makes no such call, and its owner's app says when an update is due, from the
node's version, which the app already reads. The relay identity keeps its other two sources (the build's certificate
and `relay-identity`).  
**Rationale:** One call fewer a day for every node, and none at all for a node that is not listed. The `426` already
says what the daily read said, at the moment it matters.  
**Alternatives rejected:** keeping the read for listed nodes only (two paths to the same fact); asking the app's
backend for the latest version (a party the node would contact for no service).
