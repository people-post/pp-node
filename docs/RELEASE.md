# Releasing pp-node

<!-- Moved from pp-browser's docs/ops with pp-node (capability-repos CR028), 2026-11-28; earlier history is pp-browser's. -->

pp-node releases from this repo, apart from pp-browser's app ([release-compatibility RC016](https://github.com/people-post/pp-dude/blob/main/projects/release-compatibility/DECISIONS.md#rc016--app-pp-node-and-relay-each-have-their-own-version)).
The line continues pp-browser's `pp-node/v10` tags (the last there is `pp-node/v10.0.x` on its `release/node-10.0`,
which keeps its own workflow for a 10.0.x fix); the first here is v10.1.0. The design behind it:
[release-compatibility DESIGN § Branches and tags](https://github.com/people-post/pp-dude/blob/main/projects/release-compatibility/DESIGN.md#branches-and-tags).

| Branch | Tags | Workflow | Publishes |
|--------|------|----------|-----------|
| `release/X.Y` | `vX.Y.Z-rc.<n>`, `vX.Y.Z` | [`release.yml`](../.github/workflows/release.yml) | Linux tarball → GitHub Release; image `ghcr.io/<owner>/pp-node` |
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
  `pp::node_hosting` (from `lib-v1.6.0`) and `pp::node_<service>`, and the `pp::node` namespace that pp-dude links (and will run when a user helps others). Tagged `lib-vX.Y.Z` on `main` once
  main's build passed: `git tag -a lib-vX.Y.Z <commit> -m "pp-node library X.Y.Z" && git push origin lib-vX.Y.Z`.
  Semver on that API; nothing runs, nothing is published. It starts at `lib-v1.0.0`, the `include/node/` layout.
- **The product**: the `pp-node` and `pp-node-plus` binaries and image, released as above (`release/X.Y`, candidates,
  `vX.Y.Z`). The two numbers are independent; `release.yml` triggers on `v<digit>…` only, never on `lib-v*`.

**Pins:** pp-dude's `main` pins any `lib-v*` tag. Its release branches pin only one whose commit a released `vX.Y.Z`
contains (`git merge-base --is-ancestor lib-vA.B.C vX.Y.Z`), which its CI checks: an app ships only node code a
release tested. When a release changes the library, its commit gets a `lib-v*` tag too. A ruleset keeps `lib-v*`
tags from being moved or deleted. The `vX.Y.Z-dev.<n>` dev tags this replaces stay as history.

## Release candidate → release

1. Cut the branch from main: `git push origin <commit on main>:refs/heads/release/10.1`.
2. Tag a candidate on it: `git tag -a v10.1.0-rc.1 <commit> -m "pp-node 10.1.0-rc.1" && git push origin v10.1.0-rc.1`.
   The workflow builds it once, with its final version `10.1.0`, pushes `ghcr.io/<owner>/pp-node:10.1.0-rc.1` (and
   `:v10.1.0-rc.1`), runs the L0 smoke on that image and makes the GitHub prerelease `pp-node 10.1.0-rc.1` with the
   tarball.
3. Test the candidate. A fix lands on main, is backported to `release/10.1`, and gets the next candidate (`-rc.2`).
4. Release the candidate that passed by tagging **its commit**: `git tag -a v10.1.0 <commit of v10.1.0-rc.N> -m
   "pp-node 10.1.0" && git push origin v10.1.0`. Nothing is rebuilt: the `promote` job re-tags that image
   (`docker buildx imagetools create`: same digest) as `:10.1.0`, `:v10.1.0` and, when it is the newest `vX.Y.Z`,
   `:latest`, and publishes the GitHub release with the candidate's tarball (its SHA-256 listed).

A hotfix is the same from the affected release branch: `v10.1.1-rc.1`, then `v10.1.1` on its commit. The guard refuses
`vX.Y.Z-rc.<n>` once `vX.Y.Z` exists, any other tag form, and a tag whose commit is not on `release/X.Y`.

The version comes from the tag (passed as `PP_RELEASE_VERSION`); `PP_VERSION` in
[`CMakeLists.txt`](../CMakeLists.txt) matters only to dev builds; when a minor's release branch is cut, raise it on main to the next minor.

**Internal build:** Actions → **release** → Run workflow with a ref on main (refused otherwise). It builds
`X.Y.Z-dev.<sha>` (X.Y.Z is `PP_VERSION` in [`CMakeLists.txt`](../CMakeLists.txt): the line main is building), pushes that image, runs the L0 smoke, and tags the commit `node-internal/<YYYY-MM-DD>.<n>` (UTC
date, `n` the next free that day). No GitHub Release.

## Workflow

[`release.yml`](../.github/workflows/release.yml), for a candidate or an internal build:

- `guard`: the tag form and release branch, or (Run workflow) that the ref is on main
- Ubuntu 24.04 build via [`scripts/platform/pp_node_package_linux.sh`](../scripts/platform/pp_node_package_linux.sh),
  with the repository's relay ids and backend URLs (release builds without them name the relay id `pending` and do
  not register: [CONFIGURATION § pp-node relay identity](CONFIGURATION.md#pp-node-relay-identity))
- Push `ghcr.io/<owner>/pp-node:<tag version>` and `:v<tag version>`
- L0 HTTP smoke ([IMAGE_SMOKE.md](../packaging/pp-node/IMAGE_SMOKE.md))
- Candidate: GitHub prerelease `pp-node X.Y.Z-rc.<n>` with the Linux tarball. Internal build: the `node-internal/…` tag

For a release (`vX.Y.Z`) only `guard` and `promote` run.

## Artifacts

`<version>` is X.Y.Z for a candidate and its release alike: a release's files are its candidate's.

| Artifact | Contents |
|----------|----------|
| `pp-node-<version>-linux-amd64.tar.gz` | Stripped binary + config example + systemd unit |
| `ghcr.io/people-post/pp-node:<tag version>` | Same binary on `ubuntu:24.04` (`X.Y.Z-rc.<n>` for a candidate; its release adds `X.Y.Z`) |

```bash
docker pull ghcr.io/people-post/pp-node:10.1.0

docker run --rm -it \
  --cap-add=NET_BIND_SERVICE \
  -e PP_BROWSER_PIN=... \
  -e PP_NODE_AMP_UDP_PORT=443 \
  -e PP_NODE_DATA_DIR=/var/lib/pp-node \
  -e PP_NODE_STATUS_ADDR=0.0.0.0:18518 \
  -v pp-node-data:/var/lib/pp-node \
  -p 443:443/udp \
  -p 18518:18518 \
  ghcr.io/people-post/pp-node:10.1.0
```

Deploy overlays: [CONFIGURATION.md](CONFIGURATION.md#pp-node-deploy-overlays). Local compose / L0–L1 smoke:
[IMAGE_SMOKE.md](../packaging/pp-node/IMAGE_SMOKE.md), [BUILD.md](BUILD.md).

## Checklist

### Candidate (`vX.Y.Z-rc.<n>`)

- [ ] The commit is on **`release/X.Y`**
- [ ] What changed since the last tag: `./scripts/dev/pp_node_closure.sh --build <dir>` (build-derived: closure files
      changed since the newest `vX.Y.Z` / `vX.Y.Z-rc.<n>` tag + sibling pin bumps; info only)
- [ ] Local L0 (and L1/L2 N-FANOUT if the probe is built) green — [IMAGE_SMOKE.md](../packaging/pp-node/IMAGE_SMOKE.md)
- [ ] GHCR package visibility set if public pulls are required
- [ ] Protocol/compat note if this release breaks older apps

### Release (`vX.Y.Z`)

- [ ] The candidate that passed is tagged on **this commit** and its GitHub prerelease exists

## Deferred

| Item | Notes |
|------|-------|
| Multi-arch (`linux/arm64`) | amd64 only for now |
| L1 / L2 N-FANOUT / N-CAP in release CI | Local scripts done; CI optional — [IMAGE_SMOKE.md](../packaging/pp-node/IMAGE_SMOKE.md) |
