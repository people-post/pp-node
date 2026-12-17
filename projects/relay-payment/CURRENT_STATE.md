# Paying a relay — current state

**2026-12-16:** steps 1 and 2 are built.

- Step 1: `PaymentStore` (`<profile dir>/relay/payments.db`), `RelayOffers` with `offers` and `offer-set` in the
  contract's check order, and the owner's key kept at the claim (`relay-owner-key.json`, RP002). A priced offer is
  refused until step 3. The relay's stores share one SQLite helper (`RelaySqlite`).
- Step 2: `PaymentWatcher` over a `PaymentLedger` interface, tested on a fake ledger: quotes, counted transfers,
  cursors and paid time in the store; reading from the final height when a quote is made; counting once; crediting
  once; the 7 days' keep; stopping on another network or genesis, a history in doubt, or 3 failed reads. Nothing
  builds a watcher yet: no quote is made before step 3.
- Step 3, begun: pp-ledger lib-v4.4.0 pinned; the ledger capability reads network cards and a network's final
  transfers through pp-ledger's client (`ChainReader`); the payment settings (`node.relay.payment_*`) are read.

Next: the rest of step 3 waits for pp-cpp-core's payment codecs (`pay-quote`, the offer's `pay_to`): the quote call,
priced offers, and the node app joining `ChainReader` to the watcher. Core's pin moves in this project's pull
request. Showing it end to end needs a ledger network on lib-v4.

What exists that it builds on:

- **Registration** (`RelayRegistrations`, node-relay NR008): `register` with the owner's invite, the owner's key as
  registered, receipts and their renewal. Refusals already include `payment_required` (402), used by the mailbox.
- **The offer's codec** in pp-cpp-core (`RelayOffer`, `ReadSignedRelayOffer`), without `pay_to` yet.
- **The ledger:** pp-node pins pp-ledger lib-v4.4.0, whose client reads `TX_TO_ACCOUNT` (transfers to an account in
  final blocks) over Amp; the node's ledger role shows how its client runs on the node's mesh.
