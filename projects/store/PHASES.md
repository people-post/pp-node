# The store on a node relay — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [DESIGN.md](DESIGN.md). Nothing is built
before the design is accepted and pp-specs' contract for these calls exists. One pull request, a commit per step.

1. **The id.** The tree hash (leaf, inner, id, proofs) in the lower crypto library, with pp-specs' vectors; pp-node
   moves its pin. *Shows:* the vectors pass on every platform.
2. **The store.** `StoreDb`, `BlobFiles` (`<profile dir>/store/`): blobs, holds, the quota per holder and the budget
   once, the reservation, standing and grace, the read allowance, the sweeper. *Shows:* every limit and expiry on a
   fake clock.
3. **The calls.** `RelayStore` (`store-hold`, `store-release`, `store-list`, `store-report`) on the relay protocol,
   with standing as the gate. *Shows:* an account holds, lists and releases in-process; a hold of a blob the node has
   needs no upload.
4. **The bytes.** `StoreEndpoint` on `/pp/relay-store/1.0.0`: `put` and `get` with proofs, the window, resume from
   `need`, the link check, the stranger caps. *Shows:* a blob put out of order and read back over an in-memory mesh,
   a bad chunk refused, a call on a carrier link refused.
5. **Keeping bytes true.** Checks on read, `StoreScrubber`, `damaged` and repair by `put`. *Shows:* a flipped chunk
   found, told and repaired.
6. **Public blobs and the end.** `anyone` holds and `anyone_by`, reports, withholding; `relay-end` with `end-set` and
   `offers`' `end`. *Shows:* a stranger reads a public blob within its cap; a withheld blob answers `blob_withheld`.
7. **Operators.** Settings, `pp-node operator store`, `/metrics`, the status page's store lines (with home-node hn3),
   docs/CONFIGURATION.md and METRICS.md. *Shows:* an owner sees what the store holds and why it doesn't serve.
8. **The lab.** A put and a get between two lab clients through one pp-node-plus; refused over a circuit and when
   full. *Shows:* the phase's end, on the real binary.
