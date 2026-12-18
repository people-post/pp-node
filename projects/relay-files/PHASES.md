# Files on a node relay — phases

Ordering only; status lives in [CURRENT_STATE.md](CURRENT_STATE.md). Design: [DESIGN.md](DESIGN.md). Nothing is built
before the design is accepted and pp-specs' contract for these calls exists. One pull request, a commit per step.

1. **The store.** `FilesStore` (`<profile dir>/files/`): rows, the reservation, appending chunks, the keep time,
   downloads per account, the sweeper. *Shows:* every limit and expiry on a fake clock.
2. **The calls.** `RelayFiles` (`file-start`, `file-complete`, `file-delete`, `file-list`) on the relay protocol, with
   the registration and paid-time gates. *Shows:* an account starts, completes, lists and deletes a file in-process.
3. **The bytes.** `FileEndpoint` on `/pp/relay-file/1.0.0`: `file-put` and `file-get`, the window, resume, the link
   check. *Shows:* a file put and fetched over an in-memory mesh, resumed after a break, refused on a carrier link.
4. **Operators.** Settings, `pp-node operator files`, `/metrics`, the status page's files lines (with home-node hn3),
   docs/CONFIGURATION.md and METRICS.md. *Shows:* an owner sees what files hold and why a node doesn't serve them.
5. **The lab.** An upload and a fetch between two lab clients through one pp-node-plus; refused over a circuit and
   when full. *Shows:* the phase's end, on the real binary.
