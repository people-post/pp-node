# Node services — current state

**As of:** 2026-12-01

Design only, written with pp-specs [programs/node-services](https://github.com/people-post/pp-specs/tree/main/programs/node-services)
on 2026-11-29. The catalogue's built services are the core ones (circuit and media relays, DHT, directory, the ledger role); the
mailbox is being built in [node-relay](../node-relay/CURRENT_STATE.md). Every other service in the catalogue is new.

- **Built (2026-12-01):** pp-specs NS016's provider receipt at the relay role, its provider's registrar: it issues,
  renews and revokes receipts signed with its certified signing key (7 days), and checks them where the relay protocol
  takes one ([node-relay CURRENT_STATE](../node-relay/CURRENT_STATE.md)). Other services of a provider on this node
  read the revokes it holds in-process (`RelayRegistrations::ReceiptRevokes`).

- **Accepted:** SV001 core and plus, SV007 the relay role in `capabilities/relay/`, each service its own folder, SV008 each service names its type, SV004 metering through banks, SV005 keepers,
  delegates, watchtowers and sequencers, SV006 Keep's duties.
- **Proposed:** SV002 the form, SV003 the node relay as its first instance.

## Next

1. The community sequencer's form (after the program designs community ordering).
2. The personal store's form, with SV006's durability and exit answers.
