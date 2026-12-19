# store — capability docs

The store, a service a relay serves (projects/store, pp-specs [`contracts/relay/STORE.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/STORE.md)): the accounts registered at the relay keep files here as opaque blobs, each named by its tree hash and kept while someone holds it. It runs only while the [relay role](relay.md) does: its calls (`store-hold`, `store-list`, `store-release`, `store-report`) join the role's endpoint, and the bytes move on its own protocol (`StoreEndpoint`), only on direct or punched links. It has its settings, its state, its files and its keepers (`StoreSettings`, `StoreDb`, `BlobFiles`, `RelayStore`, `StoreEndpoint`, `StoreSweeper`, `StoreScrubber`, `StoreService`; `node.store.*`, on by default): `<profile dir>/store/store.db` and `<profile dir>/store/blobs/`. The operator reads and acts on it with `pp-node-plus operator store` (`StoreOperatorCommand`). An add-on of `pp-node-plus`; the default `pp-node` never links it. Headless; its code is in namespace `pp::node::store`, and its library defines `PP_NODE_HAS_STORE`.

**Paths:** headers [`include/node/store/`](../../include/node/store/) (`"node/store/…"`), sources [`src/store/`](../../src/store/). Its targets are in [`src/store/CMakeLists.txt`](../../src/store/CMakeLists.txt); its tests carry the CTest label `capability:store`. These docs stay with the capability.

**Below it:** the relay role, people, net and the base.

## Docs about it

- Configuration and operator commands: [CONFIGURATION § pp-node services](../../docs/CONFIGURATION.md#pp-node-services-node)
- Metrics: [METRICS.md](../METRICS.md) (`pp_store_*`)
- Contracts: pp-specs [`contracts/relay/STORE.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/STORE.md), [`contracts/relay/PROTOCOL.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/PROTOCOL.md)
- Projects: [store](../../projects/store/), [node-relay](../../projects/node-relay/), [node-services](../../projects/node-services/)
