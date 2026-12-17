# Paying a relay — current state

**2026-12-16:** steps 1 to 4 are built.

- Step 1: `PaymentStore` (`<profile dir>/relay/payments.db`), `RelayOffers` with `offers` and `offer-set` in the
  contract's check order, and the owner's key kept at the claim (`relay-owner-key.json`, RP002). A priced offer is
  refused until step 3. The relay's stores share one SQLite helper (`RelaySqlite`).
- Step 2: `PaymentWatcher` over a `PaymentLedger` interface, tested on a fake ledger: quotes, counted transfers,
  cursors and paid time in the store; reading from the final height when a quote is made; counting once; crediting
  once; the 7 days' keep; stopping on another network or genesis, a history in doubt, or 3 failed reads. Nothing
  builds a watcher yet: no quote is made before step 3.
- Step 3: pp-cpp-core v7.6.0, pp-specs v1.6.0 and pp-ledger lib-v4.4.0 pinned. `offer-set` runs core's
  `ReceiveRelayOfferSet`, so priced offers are taken on a network the relay can read. `pay-quote` (`RelayPayments`)
  makes and answers quotes, with its cursor read from the ledger when a quote is made. The ledger capability reads
  network cards and final transfers (`ChainReader`); the node app joins them to the relay (`NodePaymentLedgers`), from
  the settings (`node.relay.payment_network`, `_ledger`, `_genesis`) and the networks folder.

- Step 4: on a priced relay `register` and the receipt's renewal need paid time from every account but the owner,
  and end no later than it (`payment_required`, 402); pricing ends no registration. A quote needs the offer's
  `pay_to` account to exist on the ledger (`payment_unavailable` otherwise).

Next: step 5, operators and the lab: `pp-node operator offers` / `operator payments` (and moving a cursor after a
rewind), `/status` and `/metrics`, the docs; the node lab's run on a ledger network on lib-v4.

What exists that it builds on:

- **Registration** (`RelayRegistrations`, node-relay NR008): `register` with the owner's invite, the owner's key as
  registered, receipts and their renewal. Refusals already include `payment_required` (402), used by the mailbox.
- **The offer's codec** in pp-cpp-core (`RelayOffer`, `ReadSignedRelayOffer`), without `pay_to` yet.
- **The ledger:** pp-node pins pp-ledger lib-v4.4.0, whose client reads `TX_TO_ACCOUNT` (transfers to an account in
  final blocks) over Amp; the node's ledger role shows how its client runs on the node's mesh.
