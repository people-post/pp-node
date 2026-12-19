# A node at home — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [DESIGN.md](DESIGN.md). One pull request
per phase, a commit per step.

- [x] **hn1 Packages** (HN001). arm64 beside amd64 on the Debian 12 baseline: tarball, Debian package, one container
  manifest. *Shows:* a release runs on a Raspberry Pi with Debian 12 and on Ubuntu 24.04, both architectures, and the image
  runs from a home server's container screens.
- [x] **hn2 First run and claim** (HN003–HN005). First-run mode, the setup page, the PIN kept for restarts, the claim
  code and the `claim` op, the reset. Its contract lands in pp-specs first, and the app's side is fl1's. *Shows:* a
  node started from the image is set up and claimed from a browser and the app, with no shell.
- [x] **hn3 The owner's status** (HN006). The page after the claim: up, reachable, in use. *Shows:* the owner reads
  the node's state on their phone's browser.
- [ ] **hn4 The Pi image** (HN002, decided after the loop is walked once). Built per release with its update channel,
  written with Raspberry Pi Imager. *Shows:* fl2 for a person with no shell and no box but a Pi.
- [x] **hn5 Reachable at home** (HN007, HN008; after pp-cpp-mesh's home-reach project). Mapping and reservation turned
  on, media relay off on the relayed rung, the relays in the node's link (a pp-specs contract change), the three
  answers on the page. *Shows:* fl3: a node behind an ordinary home router is
  reached by a friend's app (the app's side: reading the link's relays, with its next pins).
- [ ] **hn6 Named parties** (HN009–HN011; pp-specs NS018; after pp-cpp-mesh's items in DESIGN § 8). The two settings
  and the old names, the hop policy from the helpers, listed off, the `426` rule in place of the daily client-compat
  read, the page's kind line and "Who this node talks to", `parties`, `pp-node operator status`. *Shows:* an operator
  reads every outside party their node talks to, and a private node talks to none on its own.
