# relay — capability docs

The relay role, an add-on of `pp-node-plus` (node-services SV007, node-relay NR001): with it on, the node is a relay, a serving endpoint of its owner that accounts register with (pp-specs `contracts/relay` § Names). It serves the relay protocol over Amp (`/pp/rpc/relay/1.0.0`: `RelayEndpoint`, one call per channel, run on a worker) from a router each service adds its calls to (`RelayCallRouter`), and proves who it is with its certificate (`node.relay.certificate`, `relay_identity`), which `pp-node operator` requests, installs or, for one person, self-certifies (`RelayOperator`, `RelayOperatorCommand`; NR012). NR3 adds registration, invites and offers; from NR6 it wakes phones through the org's push gateway. The services a relay serves are capabilities of their own that start only while the role runs: the [mailbox](../../mailbox/docs/README.md) first, then lockers, cards and files. They read their settings with this capability's `ServiceSettings`. Its files will be in `<profile dir>/relay/` (registrations, invites); nothing is written there yet. Only `pp-node-plus` links add-ons. The default `pp-node` never does, and its build checks that. Headless; its code is in namespace `pbr::relay`, and its library defines `PP_NODE_HAS_RELAY`. Both binaries are built from `apps/node/`. Off until `node.relay.enabled`.

**Paths** (under this folder; includes read as before, e.g. `"domain/relay/…"`): [`src/domain/relay/`](../src/domain/relay/). Its targets are in [`CMakeLists.txt`](../CMakeLists.txt); its tests carry the CTest label `capability:relay`.

**Below it:** people, net and the base (beside node, not on it) ([capability-repos DESIGN § Target](https://github.com/people-post/pp-browser/blob/main/projects/capability-repos/DESIGN.md#target), [SRC_LAYOUT § Capabilities (across layers)](https://github.com/people-post/pp-browser/blob/main/docs/architecture/SRC_LAYOUT.md#capabilities-across-layers)).

## Docs about it

- Architecture: [BUILD § Headless mesh node (`pp-node`)](../../../docs/BUILD.md)
- Contracts: the relay protocol, pp-specs [`contracts/relay/`](https://github.com/people-post/pp-specs/tree/main/contracts/relay)
- Projects: [node-relay](../../../projects/node-relay/), [node-services](../../../projects/node-services/)
- Decisions: [NR001](../../../projects/node-relay/DECISIONS.md#nr001--two-tiers-pp-node-and-pp-node-plus-one-build-for-every-add-on), [SV007](../../../projects/node-services/DECISIONS.md#sv007--the-relay-role-lives-in-capabilitiesrelay-each-service-in-a-folder-of-its-own)

This folder holds the capability's own docs and leaves with its code when the capability leaves pp-browser ([CR025](https://github.com/people-post/pp-browser/blob/main/projects/capability-repos/DECISIONS.md#cr025--documentation-lives-with-what-it-describes-pp-specs-public-holds-shared-contracts-vectors-and-cross-repo-programs), [CR005](https://github.com/people-post/pp-browser/blob/main/projects/capability-repos/DECISIONS.md#cr005--move-a-capability-only-when-a-second-app-needs-it)).
