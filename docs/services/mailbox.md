# mailbox — capability docs

The mailbox, a service a relay serves (node-services SV007, node-relay NR3): store-and-forward for the accounts registered at the relay, which holds each one's mail until its devices fetch it (Reach, pp-specs node-services NS014). It runs only while the [relay role](relay.md) does, and NR3 plugs its calls (`send`, `poll_inbox`, `ack_inbox`, `clear_inbox`, `stream_history`, `watch`) into the role's endpoint; a `watch` is held on its channel (at most 8 per peer and 16384 in all, `rate_limited` past them), dropped when the channel closes, and closed when the mailbox stops. It has its settings, its store and its calls (`MailboxSettings`, `MailboxStore`, `MailboxCalls`, `MailboxService`; `node.mailbox.*`, on by default), answering as the HTTPS relay's messenger: every account's mailbox in one SQLite file, `<profile dir>/mailbox/mailbox.db`. An add-on of `pp-node-plus`; the default `pp-node` never links it. Headless; its code is in namespace `pp::node::mailbox`, and its library defines `PP_NODE_HAS_MAILBOX`.

**Paths:** headers [`include/node/mailbox/`](../../include/node/mailbox/) (`"node/mailbox/…"`), sources [`src/mailbox/`](../../src/mailbox/). Its targets are in [`src/mailbox/CMakeLists.txt`](../../src/mailbox/CMakeLists.txt); its tests carry the CTest label `capability:mailbox`. These docs stay with the capability.

**Below it:** the relay role, people, net and the base.

## Docs about it

- Configuration: [CONFIGURATION § pp-node services](../../docs/CONFIGURATION.md#pp-node-services-node)
- Contracts: the relay protocol's calls, pp-specs [`contracts/relay/PROTOCOL.md`](https://github.com/people-post/pp-specs/blob/main/contracts/relay/PROTOCOL.md)
- Projects: [node-relay](../../projects/node-relay/) (NR007's limits), [node-services](../../projects/node-services/)
