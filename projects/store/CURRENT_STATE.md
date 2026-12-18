# The store on a node relay — current state

**2026-12-18:** design in draft (ST001–ST016 proposed); nothing built. Hongwei set files as the first loop's next
phase, then the same day settled that files and storage are one store service, some data permanent and some with
expiry, decentralized, not knowing the use. This design replaces relay-files (RF001–RF012); DESIGN § 10 says what
falls away. It joins the first walk (fl5) only if it is ready first; the walk doesn't wait for it.

- The contract is written in pp-specs `contracts/relay/` (the store's calls, the id rule and its vectors, the end
  notice) with this design; the design follows it where they differ.
- Waits for: Hongwei's acceptance of the whole (this design, the contract, the app's reference version), and the id
  rule's confirmation by the crypto library's owner.
- A message changes only between updated apps: a new attachment reference version carries the blob id.

What exists that it builds on:

- **The relay role:** registration, invites and their revoke (NR008), paid time and admission (relay-payment), offers
  and `offer-set` (the end notice is set the same way), the relay protocol's endpoint over Amp (`RelayEndpoint`).
- **The mailbox** (`capabilities/mailbox/`): how a service plugs into the role, its settings and its store.
- **Amp:** the Bulk channel class (`AmpChannelLimits::kMaxBulkFrameBytes`), held channels, and a call's link kind
  (`ServedRequest::link`, `SnapshotOf`); the reachability snapshot's `measured_at` for the reach hint.
