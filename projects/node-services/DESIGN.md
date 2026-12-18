# Node services — design

The services a pp-node may provide, placed by the master idea in pp-specs
[programs/node-services](https://github.com/people-post/pp-specs/tree/main/programs/node-services): a service is a
cell of function (Move, Keep, Find, Compute, Attest) × who (self, pair, group, public) × when (live, deferred,
durable), and nodes are the layer of data and availability, trusted for neither truth nor value. This project is the
nodes' part: the catalogue, the rule for core and plus, and the form every service fills in. Decisions are in
[DECISIONS.md](DECISIONS.md) (SV), status in [CURRENT_STATE.md](CURRENT_STATE.md). The first service built this way
is the mailbox ([node-relay](../node-relay/)).

The names are pp-specs [contracts/relay § Names](https://github.com/people-post/pp-specs/blob/main/contracts/relay/README.md#names):
a **provider** (the operator's authority) owns **relays** (its serving endpoints, which accounts register with); a
relay serves **services**, the **mailbox** first. **Circuit relay**, **media relay** and **ledger relay** are always
written in full, and "message relay" is retired.

## 1. Core and plus

[NR001](../node-relay/DECISIONS.md#nr001--two-tiers-pp-node-and-pp-node-plus-one-build-for-every-add-on)'s rule, for
every service ([SV001](DECISIONS.md#sv001--core-holds-nothing-for-anyone-every-stateful-service-is-a-plus-add-on)):
core `pp-node` helps the mesh and holds nothing for anyone; a service that keeps data or acts for accounts is a
`pp-node-plus` add-on, its own capability, off by default, offered by its owner.

A pp-node-plus with its **relay role** on is a relay. The role lives in `capabilities/relay/`
([SV007](DECISIONS.md#sv007--the-relay-role-lives-in-capabilitiesrelay-each-service-in-a-folder-of-its-own)): the relay protocol's endpoint (both bindings), the relay's certificate, registration,
invites and their revoke (NR008), ownership and offers (NR011), later metering and receipts. Each service is a
capability of its own that plugs its calls into the role: `capabilities/mailbox/` first, then lockers, cards and
files. One name per unit, in code, config and on disk:

| Unit | Code | Config | Disk (`<profile dir>/`) |
|---|---|---|---|
| the relay role | `capabilities/relay/` | `node.relay.*` (on/off, certificate, owner) | `relay/` (registrations, invites) |
| the mailbox | `capabilities/mailbox/` | `node.mailbox.*` (retention, limits) | `mailbox/mailbox.db` |
| each later service | `capabilities/<service>/` | `node.<service>.*` | `<service>/` |

An operator's choices are the units switched on; any combination is a set of these folders, each kept apart (NR001),
and the app derives the user-facing types from the services the relay serves.

## 2. The catalogue

Each service names the one user-facing type it belongs to (Reach, Keep, Find, Help, Value, Host: pp-specs
node-services [NS014](https://github.com/people-post/pp-specs/blob/main/programs/node-services/DECISIONS.md#ns014--six-user-facing-service-types-shown-by-type-and-by-provider)); users see types and providers, never cells.

| Service | Type | Cell | Build | Aim tier | Today |
|---|---|---|---|---|---|
| Circuit relay | Reach | Move·pair·live | core | 1 | built (`circuit_relay`) |
| Media relay | Reach | Move·pair/group·live | core | 1 | built (`media_relay`) |
| DHT, directory | Find | Find·public | core | 1 | built |
| Ledger role (ledger relay or miner) | Value | Attest·public | core, off unless asked | — | built (pp-ledger platform-integration) |
| Mailbox | Reach | Move·pair/group·deferred, with wake | plus | 1 | being built ([node-relay](../node-relay/)) |
| Store (blobs: attachments first, then personal storage and public posts) | Keep | Keep·self/pair/group/public, by the read rule | plus | 1 | designing ([store](../store/DESIGN.md), ST001; NR010) |
| Personal store (account lockers included) | Keep | Keep·self | plus | 1 | new (SV006); its bytes in the store |
| Community sequencer | Host | Attest·group (ordering, membership), anchored | plus | 1 | new (SV005) |
| Shared group state and files | Keep | Keep·group | plus | 3 | new |
| Public hosting (listings, posts) | Keep | Keep·public | plus | 2 | new; its bytes in the store (`anyone` holds) |
| Listing index (attribute and place queries) | Find | Find·public | plus | 2 | new |
| Keeper (triggers ledger deadlines for a bounty) | Value | Attest, on the ledger's behalf | plus | 2 | new (SV005) |
| Delegate (acts for an account under limited rights) | Help | Compute·self | plus | 3 | new (SV005) |
| Watchtower (for payment channels) | Value | Attest·pair | plus | later | new (SV005) |
| Transcoding, inference | Help | Compute | plus | later | new |

The push gateway is not a node service: it is the org's bridge to the platforms' push services, called by a mailbox
(NR001). Presence is answered to an audience only, by whatever already reaches that
audience (the mailbox, the mesh), not by a service of its own.

## 3. The form every service fills in

Designed once, so a new service is a page, not a design
([SV002](DECISIONS.md#sv002--every-service-fills-in-one-form)). The node relay's decisions are its first answers.

| Part | The question | The node relay's answer |
|---|---|---|
| **Cell** | Which function, who, when? | Move·pair/group·deferred |
| **Admission** | Who may use it, and how do they get in? | invite ([NR008](../node-relay/DECISIONS.md#nr008--admission-by-invite)) |
| **Offer and price** | Who offers it; the price in `pp_credit` | the owner's signed offer, price 0 for now ([NR011](../node-relay/DECISIONS.md#nr011--ownership-and-offers-ready-for-org-accounts)) |
| **Limits** | Every limit, as a setting | days, records, bytes ([NR007](../node-relay/DECISIONS.md#nr007--light-by-default-and-every-limit-a-setting)) |
| **Metering and receipts** | What is counted; the signed receipt; the bank account billed (SV004) | not yet (price 0) |
| **Retention and expiry** | How long, and what happens at the end | 7 days by default, at most 30 |
| **Privacy statement** | What the operator sees | the accounts, sizes, times and the sender's address; never content ([DESIGN § What a node relay learns](../node-relay/DESIGN.md#what-a-node-relay-learns)) |
| **Durability** | What's promised; what happens when the operator stops (SV006) | none: a mailbox delivers, devices keep |
| **Redundancy** | One provider, several, or a threshold | delivery `first` or `all` ([NR009](../node-relay/DECISIONS.md)) |
| **Exit** | How a user leaves with their data | nothing to take: delivered records are on devices |
| **Abuse and revocation** | How a user, an invite or content is cut off | revoke the invite |
| **Advertising** | The `features` the node lists and its load level | the relay protocol on the Amp binding ([NR002](../node-relay/DECISIONS.md)) |
| **Compatibility** | Versioning of its protocol | pp-specs `contracts/relay/` |

## 4. Services the ledger needs

The ledger is passive and slow (pp-ledger ledger-services). Three plus services act around it
([SV005](DECISIONS.md#sv005--keepers-delegates-watchtowers-and-sequencers-are-ordinary-accounts-on-plus-nodes)):

- a **keeper** triggers a contract past its deadline and collects the bounty the contract carries;
- a **delegate** acts for an account under rights the account granted (signed off-ledger first, as NR011's chain of
  authority; held on the ledger later);
- a **watchtower** watches payment channels, once they exist.

The **community sequencer** orders a community's log and anchors it on the ledger, so it can't show members two
orders. Each is an ordinary account of its operator, not a ledger role (pp-ledger platform-integration PI003).

## 5. Metering and money

Paid services bill bank accounts, never a ledger transaction per event
([SV004](DECISIONS.md#sv004--metering-bills-bank-accounts-against-signed-receipts)). A user pays for a service through
a payment promise whose `service_ref` names the offer (NR011); the bank settles on the ledger at finality.
