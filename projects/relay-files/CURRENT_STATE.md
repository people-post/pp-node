# Files on a node relay — current state

**2026-12-18:** design in draft (RF001–RF011 proposed), in step with pp-specs #95 (`contracts/relay/FILES.md`);
nothing built. Hongwei set it as the first loop's next phase
the same day. It joins the first walk (fl5) only if it is ready first; the walk doesn't wait for it.

- The contract for these calls is written in pp-specs `contracts/relay/` with this design; the design follows it where
  they differ (chunk size, window, code names).
- Waits for: Hongwei's acceptance of RF001–RF011, and the contract's.
- A message doesn't change: the fetch handle is derived from the file's key (RF011). Where a file goes (both copies,
  the order a reader tries) is the contract's and the app's.

What exists that it builds on:

- **The relay role:** registration, invites and their revoke (NR008), paid time and admission (relay-payment), the
  relay protocol's endpoint over Amp (`RelayEndpoint`).
- **The mailbox** (`capabilities/mailbox/`): how a service plugs into the role, its settings and its store.
- **Amp:** the Bulk channel class (`AmpChannelLimits::kMaxBulkFrameBytes`), held channels, and a call's link kind
  (`ServedRequest::link`, `SnapshotOf`).
- **The HTTPS relay's file calls:** the signed domains, bodies and codes the Amp calls reuse.
