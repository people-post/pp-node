# Paying a relay — current state

**2026-12-16:** designed ([DESIGN.md](DESIGN.md), RP001–RP007 proposed). Step 1 is next. Steps 3 and 4 wait for
pp-cpp-core's payment codecs (`relay-pay-quote`, the offer's `pay_to`) and pp-ledger's named missing account; one pin
move each, in this project's pull request. Showing it end to end needs a ledger network on lib-v4.

What exists that it builds on:

- **Registration** (`RelayRegistrations`, node-relay NR008): `register` with the owner's invite, the owner's key as
  registered, receipts and their renewal. Refusals already include `payment_required` (402), used by the mailbox.
- **The offer's codec** in pp-cpp-core (`RelayOffer`, `ReadSignedRelayOffer`), without `pay_to` yet.
- **The ledger:** pp-node pins pp-ledger lib-v4.3.0, whose client reads `TX_TO_ACCOUNT` (transfers to an account in
  final blocks) over Amp; the node's ledger role shows how its client runs on the node's mesh.
