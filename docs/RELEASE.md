# Releasing pp-node

<!-- Moved here with pp-node, 2026-11-28; earlier history is in the repository pp-node came from. -->

pp-node releases from this repo, apart from the apps: each has its own version. The line continues the `pp-node/v10`
tags cut before pp-node had its own repo (the last there is `pp-node/v10.0.x` on its `release/node-10.0`, which keeps
its own workflow for a 10.0.x fix); the first here is v10.1.0.

| Branch | Tags | Workflow | Publishes |
|--------|------|----------|-----------|
| `release/X.Y` | `vX.Y.Z-rc.<n>`, `vX.Y.Z` | [`release.yml`](../.github/workflows/release.yml) | Tarballs and Debian packages (amd64, arm64) → GitHub Release; images `ghcr.io/<owner>/pp-node`, `ghcr.io/<owner>/pp-node-plus` |
| `main` | `lib-vX.Y.Z` | none | nothing: a pin for the apps that link the services ([§ Library tags](#library-tags)) |

## Branching

| Branch | Role |
|--------|------|
| **`main`** (default) | The integration line: every PR lands here ([build CI](../.github/workflows/build.yml)). No release tag goes on main |
| **`release/X.Y`** | One per minor release, cut from main; takes `vX.Y.*-rc.<n>` and `vX.Y.*` tags. Fixes land on main first and are backported |

## Library tags

pp-node has two version lines on one `main` (decided 2026-12-03, Hongwei; as pp-ledger
[RL013](https://github.com/people-post/pp-ledger/blob/main/projects/release/DECISIONS.md#rl013--the-library-has-its-own-tags-lib-vxyz-consumers-pin-those)):

- **The library**: the public headers of what a node hosts and of the services (`include/node/`), the targets
  `pp::node_hosting` (from `lib-v1.6.0`) and `pp::node_<service>`, and the `pp::node` namespace that an app links (and
  will run when a user helps others). No file holds the library's version: a library release is the pull request that
  changes it, and once every check of that pull request passed, its merge commit on `main` is tagged (annotated):
  `git tag -a lib-vX.Y.Z <merge commit> -m "pp-node library X.Y.Z" && git push origin lib-vX.Y.Z`. Semver on that
  API; nothing runs, nothing is published. It starts at `lib-v1.0.0`, the `include/node/` layout.
- **The product**: the `pp-node` and `pp-node-plus` binaries and image, released as above (`release/X.Y`, candidates,
  `vX.Y.Z`). The two numbers are independent; `release.yml` triggers on `v<digit>…` only, never on `lib-v*`.

**Pins** (decided 2026-12-17, Hongwei): a consumer pins `lib-v*` tags, on `main` and on its release branches alike. A
library tag is the library's release: cut on a `main` whose checks passed, semver on its API. On a release branch a
pp-node or pp-ledger pin is a library tag (`TAG lib-vX.Y.Z`), never a candidate, a dev tag, a branch or a commit;
`scripts/check/check_release_pins.sh` checks that here for the pp-ledger pin, and a consumer's copy of it for its own
pins. A product release (`vX.Y.Z`) is about the network and its operators; a consumer's own candidates test what it
ships. When a release changes the library, its commit gets a `lib-v*` tag too. A ruleset keeps `lib-v*` tags from
being moved or deleted. The `vX.Y.Z-dev.<n>` dev tags this replaces stay as history.

**When the library is released** ([pp-specs DG012](https://github.com/people-post/pp-specs/blob/main/programs/dependency-graph/DECISIONS.md),
decided 2026-12-25, Hongwei): for its own changes, not to move pins.

- **A library tag goes on a change to the library's own code,** and at each release cut of an app that pins it: there
  it is tagged on exactly the set the app ships, so a release branch's library tag carries that set in its own list.
- **When the node itself needs something from below,** `main` moves its pins in a pull request of their own, with no
  library tag. `main` may then be ahead of the last library tag.
- **Between those, an app may pin a lower library ahead of this list, on a proof.**
  [`proof.yml`](../.github/workflows/proof.yml) builds and tests the commit a library tag names, with each repository
  of a set at its tag: on each system as this repository's own runs do (one text,
  [`build-suite.yml`](../.github/workflows/build-suite.yml): warnings as errors, the tools where they build, the
  sanitizers). A pin left out of the set stays at the tag's own. Every tag must name the commit given for it, checked
  before the build and again on what the build fetched. The last job prints `proof green` or `proof red`, the steps'
  branch and commit, the run and the pins every job used; the app commits that to its record. Only a run of `main`'s
  workflow is a proof: started from another branch, the steps are that branch's and the line says `trial`. A proof is
  meant for the library tags apps pin now: its steps are `main`'s and its tree is the tag's, so an old tag can fail for
  the steps' reasons, which says nothing of the set.

  ```sh
  gh workflow run proof.yml -R people-post/pp-node -f library_tag=lib-vX.Y.Z -f library_commit=<full commit> \
    -f set='pp-cpp-core=vA.B.C@<full commit> pp-cpp-mesh=vD.E.F@<full commit>'
  ```

- **A lower tag that fails a proof is a release of this library,** whatever its number says: its build (warnings
  included) or a test breaks here, the fix lands here and is tagged. A failed proof comes to this repository's owner.
- **In force since 2026-12-25,** when the app's record and check of these proofs came in. Before that, every pin
  moved by a pins pull request here, tagged as a library release.

## Release candidate → release

1. Cut the branch from main: `git push origin <commit on main>:refs/heads/release/10.1`.
2. Tag a candidate on it: `git tag -a v10.1.0-rc.1 <commit> -m "pp-node 10.1.0-rc.1" && git push origin v10.1.0-rc.1`.
   The workflow builds it once, with its final version `10.1.0`, pushes `ghcr.io/<owner>/pp-node:10.1.0-rc.1` and
   `ghcr.io/<owner>/pp-node-plus:10.1.0-rc.1` (and `:v10.1.0-rc.1`), runs the L0 smoke on each image and architecture
   and makes the draft GitHub release `pp-node 10.1.0-rc.1` with the packages. A candidate publishes no release page
   and no packages: a draft is seen only by the repository's writers. Its images are pushed as for any build.
3. Test the candidate. A fix lands on main, is backported to `release/10.1`, and gets the next candidate (`-rc.2`).
4. Release the candidate that passed by tagging **its commit**: `git tag -a v10.1.0 <commit of v10.1.0-rc.N> -m
   "pp-node 10.1.0" && git push origin v10.1.0`. Nothing is rebuilt: the `promote` job re-tags both images
   (`docker buildx imagetools create`: same digests) as `:10.1.0`, `:v10.1.0` and, when it is the newest `vX.Y.Z`,
   `:latest`, and publishes the GitHub release with the candidate's packages (their SHA-256 listed).

A hotfix is the same from the affected release branch: `v10.1.1-rc.1`, then `v10.1.1` on its commit. The guard refuses
`vX.Y.Z-rc.<n>` once `vX.Y.Z` exists, any other tag form, and a tag whose commit is not on `release/X.Y`.

The version comes from the tag (passed as `PP_NODE_RELEASE_VERSION`); `PP_NODE_VERSION` in
[`CMakeLists.txt`](../CMakeLists.txt) matters only to dev builds; when a minor's release branch is cut, raise it on main to the next minor.

**Internal build:** Actions → **release** → Run workflow with a ref on main (refused otherwise). It builds
`X.Y.Z-dev.<sha>` (X.Y.Z is `PP_NODE_VERSION` in [`CMakeLists.txt`](../CMakeLists.txt): the line main is building), pushes both images, runs the L0 smoke, and tags the commit `node-internal/<YYYY-MM-DD>.<n>` (UTC
date, `n` the next free that day). No GitHub Release.

## Workflow

[`release.yml`](../.github/workflows/release.yml), for a candidate or an internal build:

- `guard`: the tag form and release branch, or (Run workflow) that the ref is on main
- `linux`, once per architecture on its own runner (`ubuntu-24.04`, `ubuntu-24.04-arm`): both editions built in the
  Debian 12 builder (`PP_NODE_BUILDER=debian12`
  [`scripts/platform/pp_node_package_linux.sh`](../scripts/platform/pp_node_package_linux.sh); [§ The Debian 12
  baseline](#the-debian-12-baseline)), with the repository's relay ids and backend URLs (release builds without them
  name the relay id `pending` and do not register: [CONFIGURATION § pp-node relay
  identity](CONFIGURATION.md#pp-node-relay-identity)); their tarballs and Debian packages; each image pushed by digest
  and given the L0 HTTP smoke ([IMAGE_SMOKE.md](../packaging/pp-node/IMAGE_SMOKE.md))
- `images`: one manifest per edition for both architectures, `ghcr.io/<owner>/pp-node[-plus]:<tag version>` and
  `:v<tag version>`
- Candidate: a draft GitHub release `pp-node X.Y.Z-rc.<n>` with the packages (not published). Internal build: the `node-internal/…` tag

For a release (`vX.Y.Z`) only `guard` and `promote` run.

## Artifacts

`<version>` is X.Y.Z for a candidate and its release alike: a release's files are its candidate's.

`<edition>` is `pp-node` or `pp-node-plus` (projects/node-relay NR001), `<arch>` `amd64` or `arm64`.

| Artifact | Contents |
|----------|----------|
| `<edition>-<version>-linux-<arch>.tar.gz` | Stripped binary, config example, systemd unit, UDP buffer settings |
| `<edition>_<version>_<arch>.deb` | The same, installed ([§ Debian package](#debian-package)); `~` for `-` in the version (`11.0.0~rc.1`), so a candidate sorts before its release |
| `ghcr.io/people-post/<edition>:<tag version>` | The same binary on `debian:12-slim`, one manifest for both architectures (`X.Y.Z-rc.<n>` for a candidate; its release adds `X.Y.Z`) |

### The Debian 12 baseline

Every binary is built on Debian 12, the oldest system it runs on (projects/home-node HN001), so it runs there, on
Raspberry Pi OS based on it, and on everything newer (Ubuntu 24.04, Debian 13). The builder is
[`packaging/pp-node/Dockerfile.build`](../packaging/pp-node/Dockerfile.build); `PP_NODE_BUILDER=debian12` runs the
packaging script in it, and [`scripts/platform/pp_node_debian12.sh`](../scripts/platform/pp_node_debian12.sh) runs any
command there. The package step refuses a binary that needs a newer glibc or libstdc++ than Debian 12's (2.36,
`GLIBCXX_3.4.30`). A packaged build keeps warnings as warnings (`PP_WARNINGS_AS_ERRORS=OFF`): Debian 12's GCC 12 warns
falsely in bundled code. The other CI builds keep them as errors on their compilers.

### Debian package

```bash
sudo apt install ./pp-node-plus_11.0.0_arm64.deb    # or pp-node; either replaces the other and keeps the node
# then, from a device on the home network: http://<this box>.local:18518/ sets its PIN
```

It installs the binary in `/usr/bin`, the config at `/etc/pp-node/config.json` (kept on upgrade), the systemd unit,
and the UDP buffer limits (`/usr/lib/sysctl.d/99-pp-node-udp.conf`), and adds the `pp-node` user and
`/var/lib/pp-node`. A new install starts as a home node, in first-run mode (projects/home-node HN003): its page, on the
status port on the home network, asks for the PIN, and the node keeps it in `/var/lib/pp-node-pin`, readable only by
the service, so it starts again by itself. pp-node-plus has its relay role on. A server sets its PIN instead
(`systemctl edit pp-node-plus`: `[Service] Environment=PP_PIN=...`, then `systemctl restart pp-node-plus`) and may
turn the page off (`PP_NODE_FIRST_RUN=0`, `PP_NODE_STATUS_ADDR=127.0.0.1:18518`). A file named `pp-node-reset` on a
Raspberry Pi's boot partition resets the node at its next start (`pp-node operator reset` from a shell). An upgrade
restarts a running node. Removal, purge included, keeps `/var/lib/pp-node` (the node's identity),
`/var/lib/pp-node-pin` and the user; delete the folders by hand to retire the node.

### Container image

```bash
docker pull ghcr.io/people-post/pp-node:10.1.0    # amd64 or arm64, whichever the host is

docker run --rm -it \
  --cap-add=NET_BIND_SERVICE \
  -e PP_PIN=... \
  -e PP_NODE_AMP_UDP_PORT=443 \
  -e PP_NODE_DATA_DIR=/var/lib/pp-node \
  -e PP_NODE_STATUS_ADDR=0.0.0.0:18518 \
  -v pp-node-data:/var/lib/pp-node \
  -p 443:443/udp \
  -p 18518:18518 \
  ghcr.io/people-post/pp-node:10.1.0
```

A home node runs pp-node-plus with the host's network:
[`docker-compose.home.yml`](../packaging/pp-node/docker-compose.home.yml) (projects/home-node HN002). It turns on
first-run mode (`PP_NODE_FIRST_RUN=1`; the page asks for the PIN on the home network), keeps the PIN in a second named
volume (`PP_NODE_PIN_FILE=/var/lib/pp-node-pin/pin`), puts the page and status on the LAN (`0.0.0.0:18518`, home
clients only without a token) and turns on the relay role. The image itself keeps a server's defaults: without a PIN,
and without first-run mode set, it fails its start. A container screen sets the same environment and both volumes;
one that gives only one volume leaves `PP_NODE_PIN_FILE` out, and the page then says a copy of the data volume holds
the PIN.

Deploy overlays: [CONFIGURATION.md](CONFIGURATION.md#pp-node-deploy-overlays). Local compose / L0–L1 smoke:
[IMAGE_SMOKE.md](../packaging/pp-node/IMAGE_SMOKE.md), [BUILD.md](BUILD.md).

## Checklist

### Candidate (`vX.Y.Z-rc.<n>`)

- [ ] The commit is on **`release/X.Y`**
- [ ] What changed since the last tag: `./scripts/dev/pp_node_closure.sh --build <dir>` (build-derived: closure files
      changed since the newest `vX.Y.Z` / `vX.Y.Z-rc.<n>` tag + sibling pin bumps; info only)
- [ ] Local L0 (and L1/L2 N-FANOUT if the probe is built) green — [IMAGE_SMOKE.md](../packaging/pp-node/IMAGE_SMOKE.md)
- [ ] GHCR package visibility set if public pulls are required (both `pp-node` and `pp-node-plus`)
- [ ] Protocol/compat note if this release breaks older apps
- [ ] The notes owed below are in the release notes, and taken off this list

### Notes owed to the next release

- **A node with the DHT on starts walking for strangers at upgrade** (pp-cpp-mesh v16.6.0, docs/DHT.md § 8.2):
  `node.dht.help` not set follows `capabilities.dht`, so a node that takes part answers askers that ask it to walk,
  within the free pool (`node.dht.help_limits`, CONFIGURATION.md). That includes an org seed that takes part: its
  deploy's `capabilities.dht` and `node.dht.help` are settled with the release. To keep a node from helping, set
  `node.dht.help` (or `PP_NODE_DHT_HELP`) false before the upgrade. Who takes part does not change in this release.
- **A node's DHT reads its reach record** (pp-cpp-mesh v16.14.0, docs/DHT.md § 4.2, docs/PEER_REACH.md § 4): a peer
  the node's dials failed to reach is held down. Its DHT work passes it over at the addresses those dials failed at,
  until its retry time (5 min, doubling to 30 min); it stays in the routing table. The node's own lookups still ask
  it at another address that a signed record it holds names, as for a peer that moved. Held down and failed again
  at least 60 s after it went down, it is gone and leaves the table for a replacement. A query peer is never held
  down. A peer this node does not reach but others do stays in their tables, and a link it opens to this node
  counts as up.
- **pp-ledger lib-v7.8.0's B040 is a validation change at every height** (a config update can't change the network
  id). Before a network takes a ledger node of this release, its operator checks the network's history as pp-ledger's
  docs/ops/RELEASE.md § Networks and formats says: a node of the new build, started fresh from genesis, reaches the
  tip, or every `T_CONFIG` along the chain names the genesis id. Name the mixed pairs pp-ledger has passed (its
  table had 4.5 with 7.7 when this pin moved; 7.8.0's run was pending): a network mixing builds stays within them.
- **A release with the ledger role pins a pp-ledger tag its "Pairs passed" lists** (pp-ledger's docs/ops/RELEASE.md §
  Networks and formats). main pins lib-v7.11.0, and 4.5 with 7.11.0 is listed there (2026-12-25).
- **Relay payments keep a file per ledger network** in the relay folder's `ledger-certificates/`
  (`<network id in hex>.kept`): the highest beacon certificate and the lowest tip of its generation, checked again
  after a start. It never goes down while the certificate in it isn't taken yet, so one claiming a far generation
  holds the file as it is until that generation is reached; removing the file clears it, and is safe (the relay reads
  on, bounded as a fresh start is). `pp-node operator ledger-certificate <file>` hands the reader a certificate
  (`.ppcert`) published beside a network card, the node stopped; one it replaces is kept beside it
  (`<hex>.kept.replaced`), to put back if no read takes the new one.

(v11.4.0's went into its release notes: relay membership, the owner's status over Amp, who asked for what, the link-drop
crash fix, random media relay ids, log text, the shared status server. v11.3.0's went into its own: reach from links
seen, a node asking another only for what it offers, the helpers and listed settings, no daily client-compat read, who
the node talks to. v11.0.0's went into its own: the outside address behind a hand-made port forward, the ledger role's
new formats, the third-party notices.)

### Release (`vX.Y.Z`)

- [ ] The candidate that passed is tagged on **this commit** and its draft GitHub release exists

## Deferred

| Item | Notes |
|------|-------|
| L1 / L2 N-FANOUT / N-CAP in release CI | Local scripts done; CI optional — [IMAGE_SMOKE.md](../packaging/pp-node/IMAGE_SMOKE.md) |
