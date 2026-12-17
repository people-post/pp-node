# Paying a relay — current state

**2026-12-16:** step 1 is built: `PaymentStore` (`<profile dir>/relay/payments.db`), `RelayOffers` with `offers` and
`offer-set` in the contract's check order, and the owner's key kept at the claim (`relay-owner-key.json`, RP002). A
priced offer is refused until step 3. The relay's stores share one SQLite helper (`RelaySqlite`).

Next: step 2, the watcher on a fake ledger. Step 3 waits for pp-cpp-core's payment codecs (`pay-quote`, the offer's
`pay_to`); the network card's parser and the named missing account come with pp-ledger lib-v4.4.0. One pin move
each, in this project's pull request. Showing it end to end needs a ledger network on lib-v4.

What exists that it builds on:

- **Registration** (`RelayRegistrations`, node-relay NR008): `register` with the owner's invite, the owner's key as
  registered, receipts and their renewal. Refusals already include `payment_required` (402), used by the mailbox.
- **The offer's codec** in pp-cpp-core (`RelayOffer`, `ReadSignedRelayOffer`), without `pay_to` yet.
- **The ledger:** pp-node pins pp-ledger lib-v4.3.0, whose client reads `TX_TO_ACCOUNT` (transfers to an account in
  final blocks) over Amp; the node's ledger role shows how its client runs on the node's mesh.
