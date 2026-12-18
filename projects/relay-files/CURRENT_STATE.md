# Files on a node relay — current state

**2026-12-18:** design in draft (RF001–RF010 proposed); nothing built. Hongwei set it as the first loop's next phase
the same day. It joins the first walk (fl5) only if it is ready first; the walk doesn't wait for it.

- The contract for these calls is written in pp-specs `contracts/relay/` with this design; the design follows it where
  they differ (chunk size, window, code names).
- Waits for: Hongwei's acceptance of RF001–RF010, and the contract.
- What the message carries (the relay id, the `blob_id`, the token, beside today's device-direct fetch) is the
  contract's and the app's.

What exists that it builds on:

- **The relay role:** registration, invites and their revoke (NR008), paid time and admission (relay-payment), the
  relay protocol's endpoint over Amp (`RelayEndpoint`).
- **The mailbox** (`capabilities/mailbox/`): how a service plugs into the role, its settings and its store.
- **Amp:** the Bulk channel class (`AmpChannelLimits::kMaxBulkFrameBytes`), held channels, and a call's link kind
  (`ServedRequest::link`, `SnapshotOf`).
- **The HTTPS relay's file calls:** the signed domains, bodies and codes the Amp calls reuse.
