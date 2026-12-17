# Paying a relay — decisions

Rationale for [DESIGN.md](DESIGN.md). An entry is **Accepted** when Hongwei agreed it, **Proposed** while it waits for
him. What the relay answers is pp-specs' (PAYMENT.md, FL011); these are how pp-node holds it.

## RP001 — Four parts, one store of their own

**Date:** 2026-12-16  
**Status:** Proposed  
**Decision:** The relay's payment side is four parts: `PaymentStore` (`<profile dir>/relay/payments.db`), `RelayOffers`
(`offers`, `offer-set`), `PaymentWatcher` (the thread that reads the ledger) and `RelayPayments` (`relay-pay-quote`, and
the paid-time check `RelayRegistrations` asks). The store is a file of its own beside `registrations.db`.  
**Rationale:** Each part has one state and one reason to change, and is tested alone. A store of its own leaves the
registrations' schema and its released files untouched, and a relay that never has a price never writes it.  
**Alternatives rejected:** payments in `registrations.db` (a schema move on every released relay for a feature most
won't use); the watcher inside `RelayPayments` (a thread and a call surface in one part).

## RP002 — The offer is checked against the owner's registered key

**Date:** 2026-12-16  
**Status:** Proposed  
**Decision:** `offer-set` checks the offer's signature with the owner's key as registered at this relay, as invites
are. An owner not registered here can't set an offer yet: `invalid_request`, saying it must register first.  
**Rationale:** The relay already holds the owner's key that way and checks invites with it; one source of the owner's
authority for every record the owner signs.  
**Alternatives rejected:** a key in the call (the relay would have to check it hashes to the owner: the same check, a
second source); the owner's card from the directory (a network read for a local call).

## RP003 — The ledger node is the operator's setting, reached over the node's Amp

**Date:** 2026-12-16  
**Status:** Proposed  
**Decision:** The watcher reads the ledger node named by `relay.payment_ledger` (a multiaddr with its PeerId) with
pp-ledger's client, over this node's own Amp (a hosted runtime on the mesh, as the ledger role runs). With none set,
a priced relay answers `payment_unavailable`.  
**Rationale:** The contract asks for a ledger node the operator trusts: that is a choice, so a setting. Amp is how
ledger nodes talk, and the node already runs it; pp-ledger's binary read names a missing account (lib-v4.4.0), where
its HTTP service can't tell one from a node that doesn't answer.  
**Alternatives rejected:** pp-ledger's HTTP service (another service to run beside the ledger node, and the missing
account ambiguous); this node's own ledger role as the default (a node may run none; a later default when it does).
**Open:** a home owner has no shell to set it. Before the loop is walked (fl5) a priced home relay needs a default: a
ledger node the network announces, the node's own ledger role when it runs one, or a field on the home page.

## RP004 — The genesis is pinned by setting, or on first read

**Date:** 2026-12-16  
**Status:** Proposed  
**Decision:** Per `networkId`, the watcher accepts the genesis hash in `relay.payment_genesis`; without it, the first
genesis the ledger node serves for that network is kept in the store and pinned from then on. Another genesis stops
crediting (`payment_unavailable`) until a person looks.  
**Rationale:** The contract pins the network's genesis, and an owner without a shell can't type one. The relay reads
the network the owner's offer names, through the node its operator chose; pinning what it first reads there stops a
later change of chain from crediting, which is the harm the pin guards against.  
**Alternatives rejected:** a required setting (a priced relay could not start without a shell); the genesis in the
offer (a contract change, and the offer's signer is not who chooses the ledger node).

## RP005 — Counted transfers are kept as long as their reference

**Date:** 2026-12-16  
**Status:** Proposed  
**Decision:** A counted transfer's `(network, genesis, height, index)` is kept with its reference and dropped with it.
A transfer whose reference is gone isn't counted, so it can't be counted twice.  
**Rationale:** The store stays bounded by the kept references. A transfer counts only for a kept reference, so one
kept longer has nothing left to guard.

## RP006 — The watcher reads from the first open reference on, and forgets when none is open

**Date:** 2026-12-16  
**Status:** Proposed  
**Decision:** The cursor for (network, `pay_to`) starts at the ledger's `finalizedHeight + 1` when a quote opens a
reference and none was open, and is dropped when the last reference to that account is credited or dropped.  
**Rationale:** A reference can only be paid after it was issued, so nothing before it needs reading, and a relay that
sold nothing for a month doesn't read a month of blocks. Reading starts as the contract's "count only from now on".

## RP007 — A newly priced relay ends nothing; paid time caps what it issues

**Date:** 2026-12-16  
**Status:** Proposed  
**Decision:** Taking a priced offer ends no registration. From then on, `register` and the receipt's renewal need paid
time (the owner's excepted), and a registration's or a receipt's end is at most the account's paid time.  
**Rationale:** The contract's § Pricing a relay that already has friends: each friend's next renewal is where paying
starts, within a week. Capping what is issued, rather than ending what was, keeps every registration the relay already
answered for.
