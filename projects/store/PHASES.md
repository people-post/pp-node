# The store on a node relay — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [DESIGN.md](DESIGN.md). One pull request,
a commit per step. The work below pp-node comes first, in order: a streaming SHA-256 in the crypto library; the tree
code (the id, a chunk's check, proofs) in core as a narrow target, with core's client calls; pp-specs' vectors from that
first implementation. Then pp-node's store and the app's side run side by side. pp-node starts when the cross-repo
order says so.

1. **The store's state** (needs nothing from below). `StoreDb` and `BlobFiles` (`<profile dir>/store/`): blobs and
   which chunks each has, holds, the quota per holder and the budget once, the reservation at the hold, standing and
   grace (the relay role's narrow function), the read allowance per day and the strangers' caps, withheld blobs,
   `StoreSweeper`. Chunk hashing behind a small interface, faked here. *Shows:* every limit, expiry and standing on a
   fake clock; the orphan sweep after a crash.
2. **The id.** core's tree code pinned; `BlobFiles` checks chunks against the id, keeps each blob's tree and makes
   proofs. *Shows:* pp-specs' vectors pass; a chunk with a wrong proof is refused.
3. **The calls.** `RelayStore` (`store-hold`, `store-release`, `store-list`, `store-report`) on the relay protocol,
   with standing as the gate and `not_offered`. *Shows:* an account holds, lists and releases in-process; a hold of a
   blob the node has needs no upload.
4. **The bytes.** `StoreEndpoint` on `/pp/relay-store/1.0.0`: `put` and `get` with proofs, the window, resume from
   `need`, the signed open's check order, the link check, the read limits. *Shows:* a blob put out of order and read
   back over an in-memory mesh, a bad chunk refused, a call on a carrier link refused.
5. **Keeping bytes true.** Checks on read, `StoreScrubber`, `damaged` and repair by `put`. *Shows:* a flipped chunk
   found, told and repaired.
6. **Public blobs and the end.** `anyone` holds and `anyone_by`, reports, withholding; the end notice with `end-set`,
   `offers`' `end` and `limits.grace_s`; `delete_mail` 1 ending holds. *Shows:* a stranger reads a public blob within
   its cap; a withheld blob answers `blob_withheld`.
7. **Operators.** Settings, `pp-node operator store`, `/metrics`, the status page's store lines (with home-node hn3),
   docs/CONFIGURATION.md and METRICS.md. *Shows:* an owner sees what the store holds and why it doesn't serve.
8. **The lab.** A put and a get between two lab clients through one pp-node-plus; refused over a circuit and when
   full. *Shows:* the phase's end, on the real binary.
