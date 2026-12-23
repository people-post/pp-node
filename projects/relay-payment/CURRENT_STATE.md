# Paying a relay — current state

**2026-12-23:** phase 7 built (RP012, draft): the watcher reads through `CheckedLedger`, which checks the chain
itself (block 0, the authority, verified tips, blocks and their records under them, FN009's final block, `pay_to` by
account proof); `ChainReader`, the reading of a node's answers, is removed. Tested on pp-ledger's in-process test chain
with nodes that lie, fall behind or go away for days. FN010's statement is used once pp-ledger serves it.
After review: a cursor far under the final block is reached while the chain moves, a stalled catch-up fails and says
so, every tip is bounded by the highest certificate read, and a third node is reached when two stop advancing.
Merged (#140). Then: a quote or offer only glances at the ledger (a second at most), and a network it was refused on
while catching up is read on by the watcher's passes; an account's blocks are fetched once (#141). On pp-ledger
lib-v7.4.0: the beacon's statement of the final block is checked against the headers, and one the key signed that
names another block is refused and counted; a network with no heartbeat is tested. On lib-v7.5.0's test chain, a
beacon key change and a wrongly signed statement are tested, and a certificate a read shows is held even when that
read takes no tip.
The highest certificate is kept across starts, in a file per network, checked again after a start like one a node
shows; a takeover is bounded after a start (#145). On lib-v7.8.0: a rotation's certificate held out of band is
bounded by the lowest tip of its generation, kept with it, so a rotation's fresh start is closed when the relay has
the certificate and such a tip; at one generation a takeover's certificate replaces a rotation's (#148). An operator
hands the reader a certificate with `pp-node operator ledger-certificate` (DESIGN).

**2026-12-17:** steps 1 to 6 are merged (#97); admission before finality is built on its own branch.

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
  network cards and final transfers (`ChainReader`, replaced by `CheckedLedger` in phase 7); the node app joins them to the relay (`NodePaymentLedgers`), from
  the settings (`node.relay.payment_network`, `_ledger`, `_genesis`) and the networks folder.

- Step 4: on a priced relay `register` and the receipt's renewal need paid time from every account but the owner,
  and end no later than it (`payment_required`, 402); pricing ends no registration. A quote needs the offer's
  `pay_to` account to exist on the ledger (`payment_unavailable` otherwise).

- Step 5 (built): `pp-node operator offers`, `operator payments [--account]` and `operator payments reread <network>
  <pay_to> --from <height>`; `/metrics` (`pp_relay_offer_price_minor`, `pp_relay_pay_quotes{state}`,
  `pp_relay_pay_open_accounts`, `pp_relay_pay_network_available{network}`); docs/CONFIGURATION.md and METRICS.md.
- Step 6 (built): N-RELAY-PAY as a local smoke beside N-LEDGER (`scripts/test/pp_node_relay_pay_smoke.sh`): a local
  pp-ledger network from pp-ledger's smoke library, one pp-node relay, the lab client's `offer_set` and `pay_quote`, a
  real transfer by `pp-client`. It takes about an hour: pp-ledger's shortest finality is 1 h, and the watcher counts
  only final transfers. The devnet is for the end-to-end demo only.
- Step 7 (built), admission before finality (PHASES 6), in its own pull request after the first: pp-ledger lib-v4.5.0, pp-cpp-core
  v7.8.0 and pp-specs v1.7.0 pinned. The watcher reads on to the tip after each final read (`PaymentLedger::TailTo`);
  the store keeps seen transfers in memory (RP008) and answers `AdmittedUntil`; the paid-time check takes the later of
  paid time and admission; `pay-quote` answers `seen` and `admitted_until`. Tested on the fake ledger: admission and
  its end, counted and seen together, a dropped block, a resend, a ledger that can't read ahead, the credit at finality.

- RP009–RP011 (built with the store, its step 6): `offers` answers `payment_networks`, `limits` (`RelayLimitsNow`:
  the grace, `node.relay.grace_days`; the mailbox's limits while it runs; the store's while it is on) and the end
  notice `end-set` takes (`payments.db`'s `end_notice`). `offer-set` passes the mailbox's limits to core's check
  (`invalid_request` with `body.limits`) and, last, reads a priced offer's `pay_to` on the ledger
  (`PaymentWatcher::CheckPayTo`). Every `payment_unavailable`, `pay-quote`'s too, carries `body.reason`.

`/status`'s payment section and the owner's page line came with home-node hn3: the price to friends, its network,
and whether the relay can count payments there now, and why not.

What exists that it builds on:

- **Registration** (`RelayRegistrations`, node-relay NR008): `register` with the owner's invite, the owner's key as
  registered, receipts and their renewal. Refusals already include `payment_required` (402), used by the mailbox.
- **The offer's codec** in pp-cpp-core (`RelayOffer`, `ReadSignedRelayOffer`), without `pay_to` yet.
- **The ledger:** pp-node pins pp-ledger lib-v4.4.0, whose client reads `TX_TO_ACCOUNT` (transfers to an account in
  final blocks) over Amp; the node's ledger role shows how its client runs on the node's mesh.
