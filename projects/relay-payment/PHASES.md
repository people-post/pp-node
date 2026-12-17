# Paying a relay — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [DESIGN.md](DESIGN.md). One pull request,
a commit per step.

1. **The store and the offer.** `PaymentStore`; `RelayOffers` with `offers` and `offer-set` for offers at price 0 (the
   codec pp-cpp-core has). *Shows:* the owner's app sets the relay's offer and a friend's app reads it.
2. **The watcher.** The reader interface, the cursor and the counting, on a fake ledger. *Shows:* a transfer with a
   kept reference is credited once, in every case of the contract's counting.
3. **The quote** (after pp-cpp-core's codecs: `pay-quote`, the offer's `pay_to`; and pp-ledger lib-v4.4.0's network
   card parser). The reader over pp-ledger's client, the network cards and settings; `pay-quote` and its status;
   priced offers. *Shows:* an account gets a quote that matches the offer, and its status after paying.
4. **Paid time and admission** (and pp-ledger's named missing account). The paid-time check in `register` and
   `receipt`; `payment_required`; `payment_unavailable` with each reason. *Shows:* fl4's "a friend's registration is
   extended once the payment is final, and refused without it", in-process.
5. **Operators and the lab.** Settings, `operator offers` / `operator payments`, `/status` and `/metrics`, docs; the
   node lab's N-RELAY-PAY on a local ledger network (the devnet for the end-to-end demo).
