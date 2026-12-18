**2026-12-18:** design accepted (ST001–ST016, and relay-payment RP009–RP011; Hongwei); nothing built. Hongwei set
files as the first loop's next phase, then the same day settled that files and storage are one store service, some
data permanent and some with expiry, decentralized, not knowing the use. This design replaces an earlier draft,
relay-files (RF001–RF012); DESIGN § 10 says what falls away. It joins the first walk (fl5) only if it is ready first;
the walk doesn't wait for it.

- The contract is pp-specs `contracts/relay/STORE.md` (the calls, the id rule, the refusals) and
  `NODE_RELAY_RECORDS.md` (the end notice, `delete_mail` on a store, `limits`), accepted the same day.
- Waits for the work below it (PHASES): the crypto library's streaming SHA-256, core's tree code and client calls,
  pp-specs' vectors. Step 1 needs none of it and starts with the rest when the cross-repo order says so.
- A message changes only between updated apps: a new attachment reference version carries the blob id.

What exists that it builds on:

- **The relay role:** registration, invites and their revoke (NR008), paid time and admission (relay-payment), offers
  and `offer-set` (the end notice is set the same way), the relay protocol's endpoint over Amp (`RelayEndpoint`).
- **The mailbox** (`capabilities/mailbox/`): how a service plugs into the role, its settings and its store.
- **Amp:** the Bulk channel class (`AmpChannelLimits::kMaxBulkFrameBytes`), held channels, and a call's link kind
  (`ServedRequest::link`, `SnapshotOf`); the reachability snapshot's `measured_at` for the reach hint.
