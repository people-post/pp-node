# Files on a node relay — design

**Status:** Proposed (RF001–RF012, [DECISIONS.md](DECISIONS.md)); design only, nothing is built before it is accepted
([CURRENT_STATE.md](CURRENT_STATE.md)), order in [PHASES.md](PHASES.md).  
**Date:** 2026-12-18  
**Builds on:** [node-relay](../node-relay/DECISIONS.md) NR010 (files are a relay service of their own), NR007 (every
limit a setting), NR008 (admission); [relay-payment](../relay-payment/DESIGN.md) (paid time and admission);
[node-services](../node-services/DESIGN.md) § 3 (the form every service fills in); pp-specs first-loop (the next
phase after fl4) and `contracts/relay/` (the contract for these calls is written there with this design).

A friend's chat attachment waits on the node relay both people use until the other fetches it. The node holds sealed
bytes for a few days, a few times fetched, then forgets them. It is not a personal store: no backups, no history, no
promise to keep anything. When the node can't serve a file, the app takes today's path (device to device, or the
sender's HTTPS relay), so nothing that works today stops working. It ends when a file sent through a home node is
fetched by the friend through that node, and refused or skipped cleanly when it can't be.

---

## 1. What it adds

- **One node holds a file:** the relay the sender and the recipient are both registered on. The sender uploads it
  there; the message doesn't change. Both ends derive the fetch handle from the file's key the message already holds,
  for that relay (§ 3), so released apps read the message as before
  ([RF011](DECISIONS.md#rf011--the-fetch-handle-is-derived-from-the-files-key-the-relay-holds-no-secret)).
- **Its own limits** (size per file, bytes per account, keep time, downloads), reported by the relay to its accounts,
  never the mailbox's ([RF007](DECISIONS.md#rf007--its-limits-are-settings-reported-to-its-accounts)).
- **The monthly price covers files.** No metering and no price per byte (first-loop FL006): paid time and admission gate
  the files calls as they gate the mailbox
  ([RF006](DECISIONS.md#rf006--registration-and-paid-time-gate-uploads-a-file-lives-until-its-keep-time-a-revoke-or-the-end-of-paid-time)).
- **Sealed bytes only**, as the HTTPS relay's file store holds them: the app seals a file before upload.
- **Over Amp only.** No HTTPS on a home node.

## 2. The parts

A capability of its own, plugged into the relay role as the mailbox is
([RF002](DECISIONS.md#rf002--a-capability-and-a-store-of-its-own); node-services SV007):

| Part | Holds | Calls |
|------|-------|-------|
| `FilesStore` | `<profile dir>/files/files.db` (each file's row, its `fetch_id` unique on the node) and `<profile dir>/files/blobs/` (the sealed bytes, one file each) | — |
| `RelayFiles` | Nothing of its own | `file-start`, `file-complete`, `file-delete`, `file-list` on the relay protocol |
| `FileEndpoint` | The open transfers | `/pp/relay-file/1.0.0`: `file-put`, `file-get` (held Bulk channels) |
| `FilesSweeper` | Nothing | Ends pending uploads past their time, and files past their keep time, of a revoked uploader, or whose uploader's paid time and admission ended |

`RelayService` builds them on a relay with files switched on (`node.files.enabled`), beside the mailbox, and stops the
endpoint before the mesh. They ask the relay role two things through narrow functions: whether an account is
registered now, and its paid time (the same check `register` uses, admission included).

## 3. The calls

Two protocols, as the HTTPS relay splits its JSON calls from the bytes
([RF003](DECISIONS.md#rf003--control-calls-on-the-relay-protocol-bytes-on-a-bulk-protocol-of-their-own),
[RF004](DECISIONS.md#rf004--the-https-relays-calls-made-smaller-bytes-by-offset)).

**On the relay protocol** (`/pp/rpc/relay/1.0.0`, pp-specs AMP.md; bodies, signed domains and codes as the HTTPS
relay's file calls, the audience the node's PeerId):

| Call | Body (signed) | Answer |
|------|---------------|--------|
| `file-start` | `account_id`, `byte_length` | `{ blob_id, chunk_bytes, pending_expires_at }` |
| `file-complete` | `account_id`, `blob_id` | `{ blob_id, expires_at }`, once |
| `file-delete` | `account_id`, `blob_id` | `{ success: true }`; the file stops being served at once; deleting what is gone succeeds |
| `file-list` | `account_id`, `status` | `{ files: [ … each with its fetch_id ], usage: { bytes_used, quota_bytes, max_pending, max_file_bytes, keep_s, max_downloads, serving, why_not?, reach, reach_checked_at } }` |

**On `/pp/relay-file/1.0.0`** (Amp class Bulk; one held channel per transfer, `read_once` off at both ends, an 8 s
read timeout restarted by each frame). Amp's message boundaries are the framing, as in the peer blob protocol
(`/pp/blob/1.0.0`, whose push is a JSON message followed by a message of bytes): a chunk travels as a JSON head
message followed by a message of its bytes; anything else is one JSON message. No length prefix and no byte order of
our own. A chunk (at most `chunk_bytes`, 1 MiB) fits one Amp bulk message (`AmpChannelLimits::kMaxBulkFrameBytes`)
with room to spare.

**The fetch handle** (pp-specs FILES.md § The fetch handle; RF011). The app derives it; the node needs only the
second line:

```
token    = HKDF-SHA256(key = the file's key, salt = none, info = "pp-browser:relay-file-token" ‖ 00 ‖ relay id, 32 bytes)
fetch_id = SHA-256("pp-browser:relay-file-id" ‖ 00 ‖ token)
```

Both travel as base64url without padding; `fetch_id` is signed as a string. Bound to the relay's id, two relays
holding one file can't tell, and a token one relay saw is of no use at another. The node is given the `fetch_id` at
upload and sees a token only at a fetch, which it checks by hashing: it keeps no secret. One file per `fetch_id` on a
node: the first to name it, pending or complete, holds it until it is deleted or expires. The node doesn't vouch for
the bytes: a fetcher checks them against the reference's hash and key, as from any source.

- **`file-put`:** the channel's first message is the signed open (`{ "op": "file-put", "body": { account_id, blob_id,
  fetch_id, …the signed envelope } }`, domain `relay-file-put`), answered `{ status, body: { byte_length, received_bytes
  } }`: where to go on (0 when new). The node keeps the `fetch_id` with the file; a later open for the same `blob_id`
  with another `fetch_id` is `invalid_request`. A `fetch_id` another file holds is `fetch_id_taken` (409): when that
  file is the asking account's own, the answer carries its `blob_id` and `status` (`pending` or `complete`), so a client
  that lost its `blob_id` resumes it or takes it as done; for another account's, nothing. Then chunks, head `{ "offset":
  … }` and at most `chunk_bytes` of bytes, in order, each answered `{ received_bytes }` once its bytes are written and
  synced to disk (`fdatasync`); the client keeps at most 4 unanswered. The node appends: it takes a chunk only at
  `received_bytes` and only if it ends within `byte_length` (else `bad_offset`, with `received_bytes`), and holds no
  plan of parts. One `file-put` channel per file at a time: a new open replaces one still held (it is closed), so a
  resume never races a channel the client gave up on. **Resume:** a fresh channel's open answers `received_bytes`, the
  bytes the node has written, and the client goes on from there; the state lives with the side that wrote the bytes.
  `file-complete` takes the file once `received_bytes == byte_length` (else `UPLOAD_INCOMPLETE`). `BLOB_NOT_PENDING` on
  `file-put` or `file-complete` (the upload expired, or was completed already) means start again from `file-start`.
- **`file-get`:** the signed open (`{ account_id, fetch_id }`, domain `relay-file-get`, the `token` beside it,
  unsigned), answered `{ byte_length, expires_at }`. The node finds the file by `fetch_id` and takes the token only if
  it hashes to it. Nobody fetches by `blob_id`, the uploader's name for start, put, complete, delete and list. Then
  requests `{ "offset": …, "length": … }` (length at most `chunk_bytes`), each answered with head `{ offset }` and the
  bytes, fewer at the file's end; a request that starts at or past `byte_length` is refused `bad_offset`. At most 4
  unanswered. A resume is a fresh open and the offsets still wanted. A file not completed yet can't be fetched
  (`BLOB_NOT_FOUND`).
- **One signature per transfer:** the open is signed; the chunks ride the session the open authenticated.
- **Only on a direct or punched link** (§ 6).

`chunk_bytes` and the window are the contract's numbers (1 MiB, 4); `chunk_bytes` is the node's answer, so a node may
choose less.

### What the app does with them

Upload: `file-start` → one `file-put` channel → `file-complete`; the message is the one sent today. Fetch: `file-get`
on a node relay the reader and the message's sender are both registered on, never every relay it knows, else
today's path. Both transports meet at the app's file client; the HTTPS relay keeps its part plan behind it. Where a
file goes (both copies, the order a reader tries) is the contract's and the app's.

## 4. Gates

([RF006](DECISIONS.md#rf006--registration-and-paid-time-gate-uploads-a-file-lives-until-its-keep-time-a-revoke-or-the-end-of-paid-time))

- `file-start`, `file-put` and `file-complete` need the account registered and, on a priced relay, paid time or
  admission (the owner pays nothing). `file-get` needs the fetching account registered (any of its devices signs)
  and a token that hashes to the `fetch_id`: a node serves its own friends only, never whoever holds the key
  ([RF005](DECISIONS.md#rf005--a-fetch-is-signed-by-a-registered-account-and-carries-the-token)). It checks in this
  order: the signature; the registration (`not_registered`); the link (§ 6); then the `fetch_id` and the token. An
  account asking on a relayed link learns nothing about the file.
- **A file lives until the first of:** its keep time ends; its uploader is revoked; on a priced relay, its uploader's
  paid time and admission end. Receipt renewal doesn't matter: a sender whose phone is off for a week keeps its files,
  since the node copy can be a reader's only one. A file uploaded under an admission whose payment never becomes final
  goes when the admission does. Revoking an invite deletes that account's files at once.
- **Downloads are counted per account per file** (per account and `fetch_id`; `max_downloads`, 10): an account's devices
  and their retries fit, a group of any size is not limited, and a client that fetches the same file in a loop is
  stopped ([RF010](DECISIONS.md#rf010--downloads-are-counted-per-account-per-file)). A download counts when offset 0 is
  served.
- A wrong token, an unknown `fetch_id`, a file not completed yet, and an expired, deleted or used-up file, are one
  answer, `BLOB_NOT_FOUND`, as the HTTPS download's one 404, so a token can't be probed. A reader often asks without
  knowing whether a copy is there, so a miss is ordinary: an index lookup, no disk read, no download counted, bounded
  like any call by Amp's per-peer open budget. A fetcher that isn't registered gets the relay's usual answer
  (`not_registered`). Every refusal of `file-get` sends the app to today's path.
- The node holds no token; logs and metrics carry the `blob_id` and the `fetch_id` only.

## 5. Limits and a full disk

([RF007](DECISIONS.md#rf007--its-limits-are-settings-reported-to-its-accounts),
[RF009](DECISIONS.md#rf009--a-budget-a-reserve-and-a-reservation-at-start))

| Setting | Default | Bounds | What |
|---------|---------|--------|------|
| `node.files.enabled` | `true` | | Files, a service the relay serves; runs only while the relay role does |
| `node.files.max_file_bytes` | 64 MiB | 1 MiB–4 GiB | One file's sealed bytes |
| `node.files.max_account_bytes` | 256 MiB | 1 MiB–1 TiB | Pending and kept bytes per account |
| `node.files.max_total_bytes` | 2 GiB | 16 MiB–16 TiB | All files together: the node's budget |
| `node.files.disk_reserve_bytes` | 1 GiB | 0–1 TiB | Free disk files never use, so the mailbox and the node keep working |
| `node.files.chunk_bytes` | 1 MiB | 64 KiB–1 MiB | The chunk size `file-start` answers |
| `node.files.keep_days` | 7 | 1–30 | From `file-complete`; downloads don't extend it |
| `node.files.max_downloads` | 10 | 1–1000 | Downloads per account per file |
| `node.files.max_pending` | 4 | 1–100 | Uploads not completed, per account |
| `node.files.pending_hours` | 24 | 1–168 | How long an upload may stay incomplete |

- `file-start` reserves its `byte_length` against the account's and the node's budgets, so chunks can't overflow them;
  ending a pending upload frees it.
- Refusals keep the HTTPS file calls' codes where the meaning is the same: `FILE_TOO_LARGE` (400) past `max_file_bytes`;
  `QUOTA_FILE_BYTES` (429) past the account's bytes (the app's oldest-first recovery applies); `QUOTA_PENDING_COUNT`
  (429) past `max_pending`; `BLOB_NOT_FOUND`, `BLOB_NOT_OWNED`, `BLOB_NOT_PENDING`, `INVALID_BYTE_LENGTH`,
  `UPLOAD_INCOMPLETE` as theirs. Three codes are new: `bad_offset` (400, with `received_bytes`), `fetch_id_taken` (409,
  § 3), and `files_unavailable` (503) with a reason: `full` (past the node's budget, or too little disk above the
  reserve: the app falls back at once), `disk` (a write failed mid-upload; that upload ends), `relayed` (§ 6), `off`.
  `usage.why_not` names `relayed`, `full` or `off`; `disk` is one upload's failure, not a state.
- `file-list`'s `usage` reports the limits to the account; nothing is added to `relay-identity`.

## 6. Reach: by the link a call arrives on

A file moves only on a direct or punched link, never on one relayed through a circuit, whichever side's NAT made it so
([RF008](DECISIONS.md#rf008--files-move-only-on-direct-or-punched-links)). Both ends check:

- **The client** checks the kind of the link a transfer would use when it opens, and falls back otherwise.
- **The node** checks the link `file-start`, `file-put` and `file-get` arrive on (the calls that start or move bytes;
  `file-complete`, `file-delete` and `file-list` are taken on any link): Amp hands the handler the call's link
  (`ServedRequest::link`; a held channel's `PortChannel` carries it too), and `SnapshotOf(link)` says its `path_kind`
  (Direct, Punched or Carrier) and `transport`. A call on a Direct or Punched link is served; one on a Carrier link, or
  one whose `transport` is Carrier, or whose link is gone, is answered `files_unavailable` with reason `relayed`. It is
  an answer in the handler, not a refused open (Amp's admission sees only the peer and the protocol). `usage.serving` in
  `file-list` describes the link the asker is on.
- So a home node that others reach only through public nodes still serves a phone it is punched to, the common home
  without a router mapping. A channel stays on the link it opened on: a call refused on a relayed link may succeed on
  a retry once a punch completes, and the app's fallback may try once more.
- **The reach hint** ([RF012](DECISIONS.md#rf012--file-list-says-whether-everyone-can-dial-the-node-as-a-hint)):
  `file-list`'s `usage` says whether every reader could dial the node, so a sender can choose to send through it
  alone. `reach` is `direct` (the node's last reachability climb verified it from a public node, on its public address
  or a router mapping: path direct or mapped), `punch_only` (parked on public nodes: a reader gets files only on a
  punched link, which some networks never allow) or `unknown` (checking, or not reachable; read as `punch_only`).
  `reach_checked_at` (Unix ms) is when that climb ran: the mesh's reachability snapshot's `measured_at`, converted from
  its steady clock, kept while a climb is running and moved only when it changes. Climbs run at start, every 30 min
  (sooner to renew a mapping), and 2.5 s after a local network change. It is a hint: `direct` means a reader whose
  network lets UDP out can dial the node, and says nothing of a reader's own network; a mapping a router drops
  silently reads `direct` until the next climb. The link check at transfer time is the final word. `serving` stays the
  answer for the asker's own link.

## 7. What it shows

- **The owner's status page** (home-node hn3): "Files: on", or "off" or "full"; that files move on direct or punched
  links only, and when the node is reached only through public nodes, that friends get files from it only once
  their phone is punched to it; the bytes used of the budget, the number of files, the keep time, and the
  largest share any one account holds, as a fraction (no names, no per-file sizes).
- **`/metrics`:** bytes and files by state (pending, kept), refusals by code and reason, downloads.
- **`pp-node operator files`:** usage per account, and deleting an account's files, from the shell with the node
  stopped (as `operator payments`).
- **Logs:** each refusal with its reason, each sweep's count; `blob_id` and `fetch_id` only, never tokens.

## 8. The form (node-services § 3)

| Part | Answer |
|---|---|
| **Type and cell** | Reach; Move·pair/group·deferred ([RF001](DECISIONS.md#rf001--files-are-reach-not-keep)) |
| **Admission** | Registration on the relay (invite, NR008); a fetch needs the fetcher registered and a token that hashes to the `fetch_id` |
| **Offer and price** | The relay's offer; the monthly price covers files, nothing per byte (FL006) |
| **Limits** | § 5, each a setting, reported in `file-list` |
| **Metering and receipts** | None |
| **Retention and expiry** | 7 days from completion by default (1–30), 10 downloads per account; sooner when the uploader's registration ends |
| **Privacy statement** | The operator sees which account uploads, the sizes, the times, and which accounts fetch which `fetch_id` and when; and that an account it serves looked for some file at a time, even one never put there, without telling which file or from whom. Never the content (sealed by the app); a token only when a file is fetched, never kept |
| **Durability** | None: a file waits to be fetched; devices keep what they fetched |
| **Redundancy** | None on the node; the message also carries today's device-direct fetch |
| **Exit** | Nothing to take: fetched files are on devices |
| **Abuse and revocation** | Revoke the invite (its files are deleted); the operator deletes an account's files |
| **Advertising** | The relay's calls on Amp; `serving` in `file-list` |
| **Compatibility** | pp-specs `contracts/relay/` |

## 9. Tests

- `FilesStore`, `RelayFiles` and the sweeper on a fake clock: every limit, the reservation, the keep time, downloads,
  a registration ending, a revoke, the sweep of orphans after a crash.
- `FileEndpoint` over an in-memory mesh: chunks in order, `bad_offset`, a resume on a fresh channel from the bytes
  written, the window, a read timeout, a get counted once per account, a call on a carrier link refused; a
  `fetch_id` taken (by the same account: its `blob_id` and status; by another: nothing), a token that doesn't hash to
  the `fetch_id`, a miss that reads no file; pp-specs' vectors for the `fetch_id` hash.
- The node lab: an upload and a fetch between two lab clients through one pp-node-plus; a fetch over a circuit
  refused; a full node refusing.
