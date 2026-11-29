# Node services — decisions

Rationale for [DESIGN.md](DESIGN.md). The program these follow is pp-specs
[programs/node-services](https://github.com/people-post/pp-specs/tree/main/programs/node-services) (its decisions are
NS, cited with the program's name). An entry is **Accepted** where Hongwei agreed it, **Proposed** where it waits.
Outcomes move to `docs/` when they ship; mark the entry **superseded by** that doc then.

## SV001 — Core holds nothing for anyone; every stateful service is a plus add-on

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29, as node-services NS005)  
**Decision:** [NR001](../node-relay/DECISIONS.md#nr001--two-tiers-pp-node-and-pp-node-plus-one-build-for-every-add-on)'s
rule holds for every service in the catalogue: core `pp-node` keeps the mesh services (forwarders, DHT, directory)
and the ledger role; anything that keeps data or acts for accounts (mailbox, files, personal store, community
sequencer, hosting, indexes, keepers, delegates, watchtowers) is a `pp-node-plus` add-on, its own capability, off by
default, offered by its owner. A plus node may hold account lockers; core pp-node still holds none (node-services
NS005, amending pp-browser multi-device-account M023 §6 for plus).  
**Rationale:** Operators who choose to keep data take on its duties; every other node stays wipeable and small.

## SV002 — Every service fills in one form

**Date:** 2026-11-29  
**Status:** Proposed  
**Decision:** A new service is specified by the form in [DESIGN § 3](DESIGN.md#3-the-form-every-service-fills-in): its
cell, admission, offer and price, limits, metering and receipts, retention, privacy statement, durability,
redundancy, exit, abuse and revocation, advertising, compatibility. A service isn't built until each part has an
answer, even "none". The node relay's decisions (NR007–NR011) are the first answers.  
**Rationale:** Every service needs the same machinery; answering the same questions each time keeps services
consistent for users and makes a missing part visible.

## SV003 — The node relay is the first instance

**Date:** 2026-11-29  
**Status:** Proposed  
**Decision:** [node-relay](../node-relay/) is the mailbox cell (Move·pair/group·deferred) and stays its own project. A
part of the form it settles first (admission by invite, offers, limits as settings) is reused by later services
rather than designed again.

## SV004 — Metering bills bank accounts against signed receipts

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29, as node-services NS008)  
**Decision:** A paid service counts what it serves, gives the user signed receipts, and bills the user's bank account
(a payment promise naming the offer, NR011); it never puts a ledger transaction per event. Billing relay bytes never
becomes a per-message charge to contacts (pp-browser pricing P001).  
**Rationale:** Banks are the fast value tier; the ledger settles banks, not services.

## SV005 — Keepers, delegates, watchtowers and sequencers are ordinary accounts on plus nodes

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29, as node-services NS005, NS006 and NS010)  
**Decision:** A keeper (triggers a ledger contract after its deadline for the bounty it carries), a delegate (acts for
an account under rights it granted), a watchtower (watches payment channels) and a community sequencer (orders a
community's log, anchored on the ledger) are plus services run under their operator's own account. None is a ledger
role (pp-ledger platform-integration PI003: one ledger role per node). A delegate's rights are signed off-ledger first
(NR011's chain of authority) and held on the ledger later.  
**Rationale:** The ledger is passive; someone must act around it, and anyone may, for a fee. Keeping them off the
ledger roles keeps those few and well defined.

## SV006 — A Keep service states its durability and duties

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29, as node-services NS005)  
**Decision:** The reasons pp-browser multi-device-account M023 §6 kept lockers off pp-node become requirements of
every Keep service: a stated durability and what happens when the operator stops (notice, then export); quotas as
settings; abuse handling; and redundancy across providers, so losing one node never loses an account (a locker is
always held by more than one provider, or the user keeps an exported file).  
**Rationale:** A locker is needed exactly when every device is gone; a service that holds one must say what it
promises, and the user must never depend on one node.

## SV007 — What services share about their provider lives in `capabilities/provider/`

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29)  
**Decision:** Code stays one folder per service (`capabilities/<service>/`), never one per grid cell: a service can
span cells (the relay is a mailbox, cards, lockers and files), and cells shift as the design does. What every add-on
shares about its provider gets one folder, `capabilities/provider/`: registration (one per provider, a receipt signed
with the provider's authority that each of its services accepts; pp-browser profile-model PM014), invites and revokes
([NR008](../node-relay/DECISIONS.md#nr008--admission-by-invite)), ownership and offers
([NR011](../node-relay/DECISIONS.md#nr011--ownership-and-offers-ready-for-org-accounts)); later metering and receipts
(SV004). It is a library, not a service: no endpoint, linked only by pp-node-plus (core holds nothing for anyone,
SV001), its own store in `<profile dir>/provider/` and settings in `node.provider.*`; services ask it through its API
and never read its files (NR001). It holds only what is needed now; a common service interface (start, stop,
`features`, load level) waits for the second service (files), to be shaped by two real ones.  
**Rationale:** Built inside `relay/`, registration and invites would be copied, or reached into, by files, the
personal store and the sequencer.  
**Alternatives rejected:** folders by grid cell; registration and invites inside the relay; a service framework before
the second service.

## SV008 — Each service names its user-facing type

**Date:** 2026-11-29  
**Status:** Accepted (Hongwei, 2026-11-29, as pp-specs node-services NS014)  
**Decision:** Every row of the catalogue, and every service's form (SV002), names one of the six user-facing types:
Reach, Keep, Find, Help, Value, Host. The form's privacy statement, promise and price are what the app shows for it
under that type.

