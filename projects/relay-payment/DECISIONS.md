# Paying a relay — decisions

Rationale for [DESIGN.md](DESIGN.md). An entry is **Accepted** when Hongwei agreed it, **Proposed** while it waits for
him. What the relay answers is pp-specs' (PAYMENT.md, FL011); these are how pp-node holds it.

## RP001 — Four parts, one store of their own

**Date:** 2026-12-16  
**Status:** Accepted (Hongwei, 2026-12-17)  
**Decision:** The relay's payment side is four parts: `PaymentStore` (`<profile dir>/relay/payments.db`), `RelayOffers`
(`offers`, `offer-set`), `PaymentWatcher` (the thread that reads the ledger) and `RelayPayments` (`pay-quote`, and
the paid-time check `RelayRegistrations` asks). The store is a file of its own beside `registrations.db`.  
**Rationale:** Each part has one state and one reason to change, and is tested alone. A store of its own leaves the
registrations' schema and its released files untouched, and a relay that never has a price never writes it.  
**Alternatives rejected:** payments in `registrations.db` (a schema move on every released relay for a feature most
won't use); the watcher inside `RelayPayments` (a thread and a call surface in one part).

## RP002 — The offer is checked against the owner's key as the node holds it

**Date:** 2026-12-16  
**Status:** Accepted (Hongwei, 2026-12-17)  
**Decision:** `offer-set` checks the offer's signature with the owner's key as the node holds it: the key of the
account that claimed the node, kept beside the certificate at the claim (`relay-owner-key.json`), or, for a node whose
owner was set from a shell, the owner's key as registered here. Holding neither, the relay refuses the offer
(`invalid_request`). Nothing has to happen in an order between the claim, a registration and pricing. Invites keep
their check against the registered key.  
**Rationale:** The claim is signed by the owner's account, so the node already has the key when it gets an owner; the
app cannot promise to register the owner at its node before pricing it, and some owners never register there.  
**Alternatives rejected:** the registered key only (an owner who never registers could not price its relay); a key in
the call (the relay would check it hashes to the owner: the same check, a second source); the owner's card from the
directory (a network read for a local call).

## RP003 — The ledger network comes from a network card or the settings

**Date:** 2026-12-16  
**Status:** Accepted (Hongwei, 2026-12-17)  
**Decision:** The relay learns a ledger network from its network card (pp-ledger's `pp-ledger-network-card` v1: the
`networkId`, the genesis hash, nodes to ask), read with pp-ledger's library. Sources, in order: the settings
`node.relay.payment_ledger` (a node's multiaddr with its PeerId) and `node.relay.payment_genesis` (hex), for an operator
with a shell; then the cards in the node's networks folder, put there by a package or an operator. A public network's
card ships with the pp-node release that targets it; a development network's card is a file for our own runs and is
never put in a public repository. The watcher reads the card's nodes with pp-ledger's client over this node's own Amp (a
hosted runtime on the mesh, as the ledger role runs). With no card and no setting for a network, the relay makes no
quote for it (`payment_unavailable`), and `offer-set` refuses a priced offer whose `pay_to` names it
(`payment_unavailable`); a node only out of reach does not refuse the offer.  
**Rationale:** The contract pins a network's id and genesis, and both must come from the operator, never from what an
unknown node first says. A card is what a wallet pins as well, so relay and wallet agree on the network the same way.
Amp is how ledger nodes talk, and pp-ledger's binary read names a missing account, where its HTTP service can't tell
one from a node that doesn't answer.  
**Alternatives rejected:** pinning the genesis a node serves first (a relay pointed at the wrong node would pin the
wrong chain); pp-ledger's HTTP service (another service beside the ledger node, the missing account ambiguous); a
field on the home page for now (no owner has a card to paste yet).

## RP004 — Withdrawn: the genesis pin is the card's (RP003)

**Date:** 2026-12-16  
**Status:** Withdrawn (design review, 2026-12-16)  
It pinned, without a setting, the first genesis a ledger node served. A relay never pins what a node first tells it:
the network's id and genesis come from its card or the settings (RP003).

## RP005 — Counted transfers are kept as long as their reference

**Date:** 2026-12-16  
**Status:** Accepted (Hongwei, 2026-12-17)  
**Decision:** A counted transfer's `(network, genesis, height, index)` is kept with its reference and dropped with it.
A transfer whose reference is gone isn't counted, so it can't be counted twice.  
**Rationale:** The store stays bounded by the kept references. A transfer counts only for a kept reference, so one
kept longer has nothing left to guard.

## RP006 — The watcher reads from the first open reference on, and forgets when none is open

**Date:** 2026-12-16  
**Status:** Accepted (Hongwei, 2026-12-17)  
**Decision:** The cursor for (network, `pay_to`) starts at the ledger's `finalizedHeight + 1` when a quote opens a
reference and none was open, and is dropped when the last reference to that account is credited or dropped.  
**Rationale:** A reference can only be paid after it was issued, so nothing before it needs reading, and a relay that
sold nothing for a month doesn't read a month of blocks. Reading starts as the contract's "count only from now on".

## RP007 — A newly priced relay ends nothing; paid time caps what it issues

**Date:** 2026-12-16  
**Status:** Accepted (Hongwei, 2026-12-17)  
**Decision:** Taking a priced offer ends no registration. From then on, `register` and the receipt's renewal need paid
time (the owner's excepted), and a registration's or a receipt's end is at most the account's paid time.  
**Rationale:** The contract's § Pricing a relay that already has friends: each friend's next renewal is where paying
starts, within a week. Capping what is issued, rather than ending what was, keeps every registration the relay already
answered for.

## RP008 — Seen transfers are kept in memory and read again each time

**Date:** 2026-12-17  
**Status:** Accepted (Hongwei, 2026-12-17)  
**Decision:** Transfers seen in blocks not yet final are kept in the store's memory only, per reference, and replaced
by each read to the tip for that `pay_to`. A failed tail read, another network or genesis, or a `rewound` tail clears
them; a credit at finality removes what it counted. Nothing seen is written to `payments.db`.  
**Rationale:** What is not final may still go, so it is not the relay's record. Reading it again each time makes a
dropped block need no undoing and a resend land at its new block. After a restart, the first read refills it; until
then an account is not admitted, which costs it a wait of one read, never a credit.

## RP009 — The `offers` answer reports what the relay takes and enforces

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** `offers` answers, beside the offers, `payment_networks` (the ledger networks the relay can read) and
`limits` (`grace_s`, the relay's grace and shortest end notice; the mailbox's; and, while the store is on, the store's
limits it enforces now, from its settings). The node-wide budgets and the disk reserve are not reported. `limits.store`
uses `store-list` usage's key names and units, and no offer promises it.  
**Rationale:** The relay enforces the limits, so it is their source; an owner's app builds an offer from them and a
friend's app shows them, before registering. `offers` is already unsigned and read first; additive keys break no
reader. This is how NR007's "the relay reports its limits" gets built.  
**Alternatives rejected:** `relay-identity` (the certificate's answer; limits change with settings, the certificate
doesn't); `store-list` only (needs registration, and holds no mailbox limits).

## RP010 — `offer-set` refuses an offer that promises more than the relay enforces

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** An offer whose `limits` (`retention_days`, `max_records`, `max_bytes`) exceed the relay's settings is
refused `invalid_request`, with the relay's limits in `body.limits`. Less than the relay enforces is allowed.  
**Rationale:** An offer is what a friend is promised; a relay must not sign up to more than it does. Checked before
the ledger, as a local check.  
**Alternatives rejected:** clamping the offer (the relay would serve a record the owner didn't sign); refusing any
difference (an owner may promise less than a generous setting).

## RP011 — `offer-set` reads the `pay_to` account before taking a price

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** A priced offer is taken only after the relay has read that its `pay_to` account exists on the offer's
network. An account that doesn't exist is refused `payment_unavailable` (`no_account`); no ledger node answering is
refused too (`ledger_unreachable`). Every `payment_unavailable` gains `body.reason`.  
**Rationale:** A price nobody can pay is worse than no price: friends would get quotes that never credit. The owner
sets an offer from an app and can try again; a refusal now beats a wrong offer held for months.  
**Alternatives rejected:** taking the offer when the ledger can't be read, as today (an unchecked `pay_to` held until a
quote fails); checking only at the quote (the friend finds out, not the owner).


## RP012 — A transfer counts only if this node checked it

**Date:** 2026-12-23  
**Status:** Accepted (Hongwei, 2026-12-23)  
**Decision:** The watcher reads the chain itself instead of taking a ledger node's answers. Once per network it checks
block 0 against the card's genesis hash and builds the beacon's authority from block 0 and an authority proof. Each
read verifies the newest signed tip under that authority. It fetches the blocks from the held cursor up to the tip,
checks that they hash to what the tip signs, link down to the cursor's hash, and hold the records their `txRoot`
commits to. It takes as final the highest block the tip shows final by pp-ledger's rule over the held headers (FN009).
When the network serves pp-ledger's statement of the final block (FN010), the relay checks it against that block and
never takes it in the block's place (amended 2026-12-23, below). Counting (§ What the relay
counts) and admission before finality (RP008) read the records of those checked blocks. A `pay_to` account is read by
its proof in a checked block's state root. This is the only way the watcher reads. When it is built, the reading of
answers (`TX_TO_ACCOUNT` pages, the node's `finalizedHeight`, `rewound` and doubt flags) goes in the same change, with
no setting between them. [DESIGN.md](DESIGN.md) § What the relay checks itself.  
**Rationale:** A priced relay gives service for payments. Taking a ledger node's word lets a wrong node on the card
grant paid time for a transfer that never happened, or hold back a real one. The card pins which chain (RP003), not
whether a node tells the truth about it. Checked blocks leave a node one power: to be slow, by serving an old tip or
none. That is bounded and reported (DESIGN), not silent. The checks are pp-ledger's own (`AuthorityTrail::verifyTip`,
`checkBlocksUnderTip`, account proofs, FN009/FN010), as a wallet runs them, so the relay and a wallet agree.  
**Cost:** one beacon-state read and one signature check per read, plus each new block once, which is at most one per
7 s slot. Blocks not yet final are held as hashes until final, and not fetched again. The cost follows the network's
blocks, not this relay's payments: an idle chain with pp-ledger's default heartbeat (FN011, about 5 minutes) is
about 1 MB a day of empty blocks. A busy network will later want a proven list of an account's transfers (a later
pp-ledger decision, a format change). It is not needed now.  
**Alternatives rejected:** a switch between checked and unchecked reading (two paths to keep, and the weaker one
stays reachable); trusting a majority of the card's nodes (a card may name one node, and agreement is not proof);
waiting for a proven list of an account's transfers (a later pp-ledger format change, not needed at today's block
rates).  
**Note (2026-12-23, as built):** the decision text stands; this says how the authority is built. It is built per tip,
not once: each tip's own authority proof is replayed from block 0, and the trail is bounded by the highest beacon
certificate the relay holds or any node in the same read shows. A tip of a lower generation than the highest verified
in that read is refused. The highest certificate is held in memory only: after a restart the relay relies on the
node's proof again, as a fresh wallet does. [DESIGN.md](DESIGN.md) § What the relay checks itself.  
**Note (2026-12-23, kept across starts):** the highest certificate is no longer held in memory only. It is kept in a
file per network and, after a start, taken only as one a node shows out of band would be; one that doesn't check is
dropped, never a stop. A rotation's certificate still bounds nothing out of band (pp-ledger's rule), so a fresh start
against nodes that all leave it out stays open. [DESIGN.md](DESIGN.md) § What the relay checks itself.  
**Note (2026-12-23, a rotation's bound):** with pp-ledger lib-v7.8.0 (B038, B039), a rotation's certificate held out
of band is bounded by the lowest tip of its generation any read showed, and that tip is kept with the certificate; at
one generation a takeover's certificate replaces a rotation's. The fresh start is closed for a relay that has the
certificate and a tip of its generation, kept or shown; with neither it stays open, as for any reader
(pp-ledger's BEACON_AUTHORITY § Certificates out of band).  
**Amended 2026-12-23 (Hongwei), the statement is a check:** with pp-ledger lib-v7.4.0, the Decision first said the relay
takes FN010's statement when served, else FN009 over the held headers. It now always takes FN009's block and checks the
statement against it. A statement that names the same block makes the final block stated. One that doesn't verify is the
serving node's fault and is dropped. One the beacon's key signed that names another block is refused, said and counted,
and FN009's block stands, as pp-ledger's relays treat it. **Why:** the relay holds the headers FN009 reads, so the check
costs nothing. Taking the statement over the headers would let one wrong signature move the cursor past blocks this
relay checked as not final, against this decision's title. A client that holds no headers is the one that takes the
statement as its source.
