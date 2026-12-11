# Hard lab — moved to the node lab

The hard lab's design (its waves, profiles and phases, written when a browser app drove it) is replaced by
[projects/node-lab](../../projects/node-lab/): pp-node's own lab on pp-cpp-amp's lab machinery, the real `pp-node`
binary in network namespaces driven by a thin client, nightly. Where each of this lab's scenarios lands:
[node-lab DESIGN § What the compose labs become](../../projects/node-lab/DESIGN.md#what-the-compose-labs-become); the
old text is in this file's history.

The compose files stay, driven by the app's lab driver, until the node lab's
[PHASES.md](../../projects/node-lab/PHASES.md) retires them:

| File | Suites | Retired in |
|---|---|---|
| `docker-compose.hard-lab.yml` (+ the probe's hard-lab modes, at phase 8) | `hard`, `hard-w2`, `hard-w3` | phase 6 |
| `docker-compose.hard-lab-cgnat.yml`, `Dockerfile.hard-gw`, `hard-gw-entrypoint.sh` | `hard-w5` | phase 7 |
| `docker-compose.dht-lab.yml`, `Dockerfile.hard-peer`, this file | `dht` | phase 8 |

`docker-compose.relay-smoke.yml` stays: it checks the packaged image ([IMAGE_SMOKE.md](IMAGE_SMOKE.md)), not network
behaviour.
