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
6. **Admitted before it is final** (pp-specs FL012; pp-ledger lib-v4.5.0, pp-cpp-core v7.8.0). The tail read, seen
   transfers, admission until an hour past finality, `seen` and `admitted_until` in the quote. *Shows:* a friend
   registers within a minute of paying, and the credit still comes only at finality.
7. **What the relay checks itself** (RP012; pp-ledger lib-v7.2.0). Built, except FN010's statement (pp-ledger has
   not tagged it): FN009 is used until then. The authority from
   block 0, verified tips, blocks checked under them and linked to the cursor, final by FN010's statement or FN009,
   counting and admission from checked records, `pay_to` by account proof, the slow-node bounds and their metrics.
   The reading of a node's answers goes in the same change. *Shows:* on pp-ledger's test chain, a node that serves an
   invented transfer, drops a block, alters a record, or hides a newer tip gets no credit through and is reported.
