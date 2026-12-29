# The store on a node relay — design

**Status:** Accepted (ST001–ST016, [DECISIONS.md](DECISIONS.md), Hongwei 2026-12-18); built, steps 0–8
of 8 ([CURRENT_STATE.md](CURRENT_STATE.md)), order in [PHASES.md](PHASES.md).  
**Date:** 2026-12-18  
**Builds on:** [node-relay](../node-relay/DECISIONS.md) NR010 (files are a relay service of their own), NR007 (every
limit a setting), NR008 (invites and their revoke); [relay-payment](../relay-payment/DESIGN.md) (paid time and
admission); [node-services](../node-services/DESIGN.md) § 3 (the form every service fills in) and SV006 (a Keep
service states its durability and duties); pp-specs first-loop (the next phase after fl4) and `contracts/relay/` (the
contract for these calls is written there with this design).

One store service: a node relay keeps **blobs**, immutable opaque bytes named by a hash of themselves, for the
accounts that **hold** them. Some holds expire, some last until released, as a cloud store's objects do. The node
doesn't know what a blob is for: a chat attachment, a backup or a public post are all the same to it. Messaging is
the first use (an attachment held for days); an app's personal storage and public posts come later, on the same
calls. It replaces an earlier draft, relay-files (§ 10).

---

## 1. What it adds

- **Blobs, not files** ([ST002](DECISIONS.md#st002--the-node-stores-blobs-immutable-opaque-bytes)). The node keeps
  bytes and never asks whether they are sealed. A file, a folder or a post is an app's record that names blobs.
- **One id rule** ([ST003](DECISIONS.md#st003--a-blob-is-named-by-a-tree-hash-of-its-bytes-in-1-mib-chunks)): the id
  is a tree hash of the bytes in 1 MiB chunks, so any one chunk can be checked against the id alone. The node checks
  every chunk it takes and every chunk it serves.
- **Holders, not an owner** ([ST004](DECISIONS.md#st004--accounts-hold-blobs-a-blob-lives-while-anyone-holds-it)): an
  account holds a blob for a time, or until it releases it, against its quota. A blob lives while anyone holds it. If
  the node has the bytes already, a hold needs no upload.
- **A read rule per hold** ([ST005](DECISIONS.md#st005--a-read-rule-per-hold-the-relays-accounts-or-anyone)): the
  relay's accounts (the default) or anyone. Duties come with "anyone": withholding, reports, a cap for strangers.
- **The monthly price covers it.** Plans by quota; no metering and no price per byte (first-loop FL006).
- **Over Amp only**, and bytes only on a direct or punched link (§ 7). No HTTPS on a home node.

## 2. The parts

A capability of its own, plugged into the relay role as the mailbox is
([ST015](DECISIONS.md#st015--a-capability-and-a-store-of-its-own); node-services SV007):

| Part | Holds | Does |
|------|-------|------|
| `BlobTree` | Nothing | The id rule: leaf, inner and id hashes, a chunk's proof and its check. Pure; in the lower library both sides use (§ 3) |
| `StoreDb` | `<profile dir>/store/store.db`: blobs (id, length, state, which chunks it has), holds, accounts in grace, reads per day, withheld blobs | — |
| `BlobFiles` | `<profile dir>/store/blobs/`: each blob's bytes and its tree (the hashes of every level), in a folder only the node's user can read | Writes and syncs a chunk; reads a chunk with its proof |
| `RelayStore` | Nothing of its own | `store-hold`, `store-release`, `store-list`, `store-report` on the relay protocol |
| `StoreEndpoint` | The open transfers | `/pp/relay-store/1.0.0`: `put` and `get` (held Bulk channels) |
| `StoreSweeper` | Nothing | Ends holds past their time, pending holds without progress, holds whose account's grace ended; deletes blobs nobody holds |
| `StoreScrubber` | Where it got to | Reads every blob back against its id within a cycle, paced (§ 8) |

`RelayService` builds them on a relay with the store switched on (`node.store.enabled`), beside the mailbox, and
stops the endpoint before the mesh. They ask the relay role one thing through a narrow function: an account's
**standing**, active, in grace until a time, or gone (§ 5).

## 3. The id

([ST003](DECISIONS.md#st003--a-blob-is-named-by-a-tree-hash-of-its-bytes-in-1-mib-chunks); the bytes are pp-specs'
(`contracts/relay/STORE.md` § The blob id), confirmed by the crypto library's owner; the vectors come from the first
implementation.)

```
chunk i  = bytes [i·2^20, min((i+1)·2^20, byte_length)),   n = ceil(byte_length / 2^20) ≥ 1
leaf     = SHA-256(00 ‖ chunk)
inner    = SHA-256(01 ‖ left ‖ right)          the tree's shape as RFC 6962 (split at the largest power of 2 below n)
id       = 01 ‖ SHA-256(02 ‖ u64 big-endian byte_length ‖ root)        33 bytes; as text `blob:` + base64url
```

- The first byte names the scheme (01: SHA-256, 1 MiB chunks), so a later one can live beside it; a node refuses a
  scheme it doesn't know (`relay_upgrade_required`).
- A chunk's **proof** is its RFC 6962 audit path: the sibling hashes from the leaf up. A reader with the id, the
  length, a chunk and its proof checks the chunk alone; checking every chunk checks the blob.
- An empty blob has an id (one empty chunk, root SHA-256(00)), but holding it is refused (`invalid_request`):
  nothing to keep. A `byte_length` that isn't the blob's is refused the same way.
- A chunk is checked by pp-specs' rules (STORE.md § The blob id): an index at or past `n` refused before any hashing,
  the chunk's exact size, a path of exactly the length the index and `n` need, then the root rebuilt and the id
  compared. In signed bytes the id is its 33 bytes.
- `BlobTree` is shared code: the app computes ids and checks chunks with the same rule. It belongs in the lower
  crypto library both sides depend on, with pp-specs' vectors, not in pp-node.

## 4. The calls

Two protocols, the JSON calls apart from the bytes
([ST007](DECISIONS.md#st007--control-calls-on-the-relay-protocol-bytes-on-a-bulk-protocol-of-their-own)).

**On the relay protocol** (`/pp/rpc/relay/1.0.0`, pp-specs AMP.md; signed as every relay call, the audience the
node's PeerId; new signed domains, their fields after the audience as pp-specs STORE.md § The calls lists them:
`relay-store-hold` account_id, 33 bytes blob id, u64 byte_length, i64 until, u8 read (1 accounts, 2 anyone),
timestamp; `relay-store-release`, `relay-store-put` and `relay-store-get` account_id, 33 bytes blob id, timestamp;
`relay-store-list` account_id, LenUtf8 after, u64 limit, timestamp):

| Call | Body (signed) | Answer |
|------|---------------|--------|
| `store-hold` | `account_id`, `blob_id`, `byte_length`, `until` (Unix ms; 0: until released), `read` (`accounts` or `anyone`) | `{ state, until, read, chunk_count, need? }`: `complete` (held; nothing to send) or `pending` (send the chunks in `need`) |
| `store-release` | `account_id`, `blob_id` | `{}`; releasing what isn't held succeeds |
| `store-list` | `account_id`, `after?`, `limit?` (≤ 500) | `{ holds: [ { blob_id, byte_length, until, read, state, need_count? } ], next?, usage }` |
| `store-report` | Unsigned: `blob_id`, `reason` | `{}`, always; only a public blob's reports reach the operator (§ 6) |

- **`store-hold` makes or changes a hold.** Called again for a blob the account holds, it changes `until` or `read`;
  `byte_length` must match the blob's (the id binds it; else `invalid_request`). For a blob the node has whole, the
  answer is `complete` at once: no upload. Otherwise the hold is **pending** and the answer's `need` lists the chunk
  ranges still missing (`[[from, to), …]`, at most 64 ranges). A hold is taken only if it fits the account's quota and
  the node's budget, which it reserves (§ 6).
- **`state`** in a hold row: `pending`, `complete`, `damaged` (the node found chunks that no longer match; `need_count`
  says how many, and any holder repairs them with `put`, § 8) or `withheld` (the operator stopped reads, § 6).
- **`usage`**: `bytes_held`, `quota_bytes`, `holds`, `max_blob_bytes`, `max_pending`, `pending_s`, `max_hold_s`,
  `read_bytes_per_day`, `read_bytes_today`, `grace_s`, `standing` (`active` or `grace`), `grace_until?`,
  `anyone_allowed`, `ends_at?` (§ 9), `serving`, `why_not?`, `reach`, `reach_checked_at` (§ 7).

**On `/pp/relay-store/1.0.0`** (Amp class Bulk; one held channel per transfer, `read_once` off at both ends, an 8 s
read timeout restarted by each frame). Amp's message boundaries are the framing, as in the peer blob protocol
(`/pp/blob/1.0.0`): a chunk travels as a JSON head message followed by a message of its bytes; anything else is one
JSON message. A chunk (1 MiB at most) fits one Amp bulk message (`AmpChannelLimits::kMaxBulkFrameBytes`).

- **`put`** ([ST008](DECISIONS.md#st008--put-by-chunk-number-each-chunk-with-its-proof-checked-as-it-lands)): the
  signed open (`{ account_id, blob_id }`, domain `relay-store-put`) needs a hold of that account on the blob; it is
  answered `{ byte_length, chunk_count, need }`, or `{ state: "complete" }` when nothing is missing. Then chunks:
  head `{ "chunk": k, "proof": [ … ] }` and the chunk's bytes, exactly its length. The node checks the chunk against
  the id with the proof, writes it at its place, syncs it to disk (`fdatasync`, and the tree and the record of which
  chunks it has), and only then answers `{ "chunk": k, "need_count": m }`; the answer that makes `m` zero carries
  `"state": "complete"` and the blob is readable from then. A chunk that doesn't check is refused `bad_chunk` and
  dropped; the channel stays. A chunk the node has already is answered as taken, without a write. At most 4
  unanswered.
  - **Any order, any holder, any time.** Each chunk is checked alone, so chunks land in any order, from any holder's
    channel, and a resume is a fresh open whose `need` says what is left. Nothing to replace, no race to lose: two
    holders sending the same blob only send some chunks twice. No completing call: the last chunk completes it.
- **`get`** ([ST009](DECISIONS.md#st009--get-by-chunk-number-each-answer-with-its-proof)): the open is signed by an
  account (`{ account_id, blob_id }`, domain `relay-store-get`), or unsigned (`{ blob_id }`) for a public blob. It is
  answered `{ byte_length, chunk_count }`. Then requests `{ "chunk": k }`, each answered with head `{ "chunk": k,
  "proof": [ … ] }` and the chunk's bytes. At most 4 unanswered; a resume is a fresh open and the chunks still wanted.
  The node checks each chunk against the id before it sends it (§ 8); a chunk number at or past `chunk_count` is
  refused `bad_chunk`. A signed open is checked in this order: the signature; the standing (`not_registered`); the
  link (§ 7); then the blob.
  - **The audit is a get.** An app that keeps a blob with two providers asks each, now and then, for a random chunk:
    the chunk and its proof are the whole check. No call of its own.
- **One signature per transfer:** the open is signed; the chunks ride the session it authenticated.
- `blob_not_found` is one answer for an unknown blob, a pending one, one released or expired, and an accounts-only blob
  asked for by a stranger, so a stranger can't probe for blobs that aren't public. A miss is an index lookup: no disk
  read, nothing counted.

### What the app does with them

Send an attachment: compute the id, `store-hold` it (a few days, `accounts`), `put` what `need` lists, then send the
message, whose new attachment reference names the blob id (the app's, sent only between updated apps). Fetch: `get`
by id on a node relay the reader and the sender are both registered on, checking each chunk; else today's path. Keep
a file: `store-hold` with `until` 0, on two providers, with an audit now and then. The node does the same for all
three.

## 5. Who may do what, and for how long

([ST010](DECISIONS.md#st010--registration-and-paid-time-gate-adding-a-grace-period-after-standing-ends))

An account's **standing** is one of three, from the relay role:

- **active:** registered and, on a priced relay, with paid time or admission (the owner pays nothing). It may hold,
  extend, put, get, release and list.
- **in grace:** it was active and stopped: its paid time ended, its receipts lapsed, or the owner revoked it. For
  `grace_s` (30 days by default) from then it may get, release and list, and shorten or keep holds, but add nothing: no
  new hold, no later `until`, no wider read rule, no `put` (`read_only`). Its pending holds end when grace starts. When
  it is active again, grace ends. When grace ends, its holds end.
- **gone:** never registered; or registered under an admission whose payment never became final (it paid nothing, so
  it gets no grace: its holds end with the admission); or purged.

- **Purge** is for abuse, as a mailbox's "delete now": the owner's revoke with `delete_mail` 1 ends the invitee's
  holds at once as it deletes its mail (with 0 the invitee has its grace; the revoke's bytes don't change), or the
  operator purges from the shell.
- **Reads by accounts:** an account in standing (active or in grace) reads any blob that has a hold, whoever holds it.
  A friend fetching an attachment doesn't hold it. Knowing an id is what lets an account read; an app seals what isn't
  public, and an id of sealed bytes can't be guessed.
- **Reads by anyone:** a blob with at least one live `anyone` hold is public: any peer reads it, unsigned, within the
  stranger caps (§ 6).
- A hold ends at the first of: its `until`; its release; its account's grace ending or a purge; for a pending hold,
  `pending_s` without a chunk landing (any holder's), so a slow large upload that keeps moving isn't cut.

## 6. Limits, a full disk, and public blobs

([ST011](DECISIONS.md#st011--one-quota-for-all-holds-a-read-allowance-per-day-a-reservation-at-hold),
[ST006](DECISIONS.md#st006--duties-come-with-anyone-holds))

| Setting | Default | Bounds | What |
|---------|---------|--------|------|
| `node.store.enabled` | `true` | | The store, a service the relay serves; runs only while the relay role does |
| `node.store.quota_bytes` | 256 MiB | 1 MiB–1 PiB | All of one account's holds, pending ones included |
| `node.store.owner_quota_bytes` | 0 | 0–1 PiB | The owner's quota; 0: the node's budget |
| `node.store.max_blob_bytes` | 0 | 0–1 PiB | One blob; 0: the account's quota. The only size limit |
| `node.store.max_total_bytes` | 2 GiB | 16 MiB–1 PiB | All blobs together, each counted once: the node's budget |
| `node.store.disk_reserve_bytes` | 1 GiB | 0–1 TiB | Free disk the store never uses, so the mailbox and the node keep working |
| `node.store.max_hold_days` | 0 | 0–36500 | The longest `until`; 0: no limit, and only then may a hold have no end. A hold past it is refused `not_offered`, not shortened |
| `node.store.max_pending` | 4 | 1–100 | Pending holds per account |
| `node.store.pending_hours` | 24 | 1–168 | How long a pending blob may go without a chunk landing |
| `node.store.read_bytes_per_day` | 4 GiB | 0–1 PiB | What one account may read in a day (UTC); 0: no limit; the owner has none |
| `node.relay.grace_days` | 30 | 0–365 | Grace after an account's standing ends, and the shortest end notice (§ 9). The relay's, set whether or not the store is on |
| `node.store.anyone_by` | `nobody` | `nobody`, `owner`, `accounts` | Who may hold with `read: anyone` |
| `node.store.public_read_bytes_per_day` | 2 GiB | 0–1 PiB | What strangers may read in a day, all together |
| `node.store.public_peer_read_bytes_per_day` | 256 MiB | 0–1 PiB | What one stranger (one PeerId) may read in a day |
| `node.store.scrub_days` | 30 | 1–365 | Every blob is read back within this cycle (§ 8) |
| `node.store.scrub_bytes_per_s` | 8 MiB | 64 KiB–1 GiB | How fast the scrubber reads |

- **One quota for all holds.** Each holder is charged the blob's full length: what an account holds costs it the same
  whether or not someone else holds it too, and a charge never reveals that someone does. The node's budget counts
  each blob once.
- **A reservation at the hold.** A pending hold reserves its length against the account's quota and, for a blob the
  node hasn't got, against the node's budget and the disk above the reserve; the first `put` allocates the file. An
  upload that began can finish; a full node says so before any byte moves.
- **A read allowance per account per day** replaces downloads per file: it bounds a looping client on a home uplink
  whatever it loops on, and lets a group of any size fetch. Counted by the bytes served; past it, `read_limit` with
  `retry_at`.
- **Public blobs and their duties.** `anyone` holds are taken only if `anyone_by` allows the asker (`not_offered`
  otherwise). Strangers' reads are capped per peer and all together (`read_limit`). `store-report` lets anyone report a
  public blob (bounded per peer per day); the operator sees reports and may **withhold** a blob: its reads answer
  `blob_withheld`, new holds of it are refused `blob_withheld`, and its holders see `state: withheld` in their lists.
  The operator may delete its bytes too; reads still answer `blob_withheld`, so holders know it was the operator, not an
  expiry. Withholding is for public blobs; the node doesn't look into the rest, and purging an account is the tool for
  abuse there.
- **Codes** (pp-specs STORE.md § Refusals): `blob_too_large` (413) past `max_blob_bytes`; `quota_exceeded` (413)
  past the quota, with `usage`; `pending_limit` (429) past `max_pending`; `read_only` (403, an account in grace
  adding); `not_offered` (403: an `until` later than `max_hold_s` allows, no end where a limit is set, or `anyone`
  where the account may not; refused, not shortened, so the client asks within `usage`); `blob_not_found` (404, § 4);
  `blob_withheld` (451); `bad_chunk` (400, with `need_count` on a put); `blob_damaged` (409, a get of a chunk the
  node lost, § 8);
  `read_limit` (with `retry_at`); and `store_unavailable` with a reason: `full` (past the node's budget, or too little
  disk above the reserve), `disk` (a write failed; that put ends), `relayed` (§ 7), `off`. `usage.why_not` names
  `relayed`, `full` or `off`.
- The relay reports its limits in `offers` (`limits.store`, relay-payment RP009) and to each account in `usage`. The
  node's budget, the reserve and the stranger caps are the operator's and not reported.

## 7. Reach: by the link a call arrives on

Unchanged from the earlier draft ([ST012](DECISIONS.md#st012--bytes-move-only-on-direct-or-punched-links),
[ST013](DECISIONS.md#st013--store-list-says-whether-everyone-can-dial-the-node-as-a-hint)).

- **Bytes move only on a direct or punched link**, never one relayed through a circuit, whichever side's NAT made it
  so. The client checks the link a transfer would use; the node checks the link `store-hold` (when it is pending),
  `put` and `get` arrive on: Amp hands the handler the call's link (`ServedRequest::link`; a held channel's
  `PortChannel` carries it too) and `SnapshotOf(link)` says its `path_kind`. Direct or Punched is served; Carrier, a
  `transport` of Carrier, or a link that is gone is answered `store_unavailable` with reason `relayed`, in the handler.
  `store-release`, `store-list`, `store-report` and a hold that needs no upload are taken on any link. `usage.serving`
  describes the asker's link.
- **The reach hint:** `usage.reach` is `direct` (the node's last reachability climb verified it from a public node, on
  its public address or a router mapping), `punch_only` (parked on public nodes) or `unknown` (not checked yet, or not
  reachable; read as `punch_only`); `reach_checked_at` (Unix ms) is that climb's time: the mesh's reachability
  snapshot's `measured_at`, converted from its steady clock, kept while a climb runs and moved only when it changes.
  Climbs run at start, every 30 min (sooner to renew a mapping), and 2.5 s after a local network change. It is a hint:
  it says nothing of a reader's own network, a mapping dropped silently reads `direct` until the next climb, and the
  link a transfer opens on decides. The node reads its mesh's verdict at each call, as the status page does: the mesh
  keeps its last verdict while a climb runs, and a verdict that changes (a first climb's unreachable becoming relayed
  once the node parks on a public node) shows at once.

## 8. Keeping the bytes true

([ST014](DECISIONS.md#st014--the-node-checks-its-own-bytes-and-holders-repair-them))

- **Synced before answered.** A chunk is answered only once it, the blob's tree and the record that the node has it
  are on disk: what the node answered is there after a power cut.
- **Checked on every read.** Before sending a chunk the node hashes it (about 1 MiB of SHA-256: a few ms on a Pi) and
  checks it against the stored tree; the stored tree is checked against the id when it is first read after a start.
- **Scrubbed.** `StoreScrubber` reads every complete blob back against its id within `scrub_days`, at
  `scrub_bytes_per_s`, at low priority, resuming where it got to after a restart.
- **Damage is told, and repaired by any holder.** A chunk that no longer matches is marked missing; the blob's state
  becomes `damaged` for its holders (`need_count`), a get of that chunk answers `blob_damaged` (the reader goes to
  another copy), and other chunks are still served. Any holder repairs it with an ordinary `put` of the chunks `need`
  lists; the blob is `complete` again when the last one lands. A tree that no longer matches its id is rebuilt from the
  bytes, chunk by chunk.
- `/metrics` and the status page count damaged chunks: a store that keeps finding them has a failing disk.

## 9. The end notice

([ST016](DECISIONS.md#st016--a-provider-that-stops-signs-an-end-notice))

A provider that stops says when, signed, before it does; apps warn their people and move what they keep.

- **The record** (pp-specs NODE_RELAY_RECORDS § The end notice): `{ end_version, provider, relay_id, issued_at,
  ends_at, ext_b64?, signature }`, signed by the provider's key as `"pp-browser:relay-end" 00 ‖ u8 1 ‖ LenUtf8
  provider ‖ 32 bytes relay id ‖ i64 issued_at ‖ i64 ends_at ‖ ext area`. `ends_at` is Unix ms; 0 withdraws an
  earlier notice. It covers the whole relay, the mailbox too.
- **Set** by the owner's app with `end-set` (unsigned call carrying the self-signed record, as `offer-set`): the same
  checks as an offer (the owner's key held, the signature, this relay and its owner, `issued_at` at most 5 minutes ahead
  and later than the held notice's), and `ends_at` 0 or at least `grace_s` after `issued_at`, so every account gets at
  least its grace to move. `grace_s` is the relay's (`node.relay.grace_days`) whether or not the store is on: one number
  for the grace and the shortest notice, reported as `limits.grace_s` in `offers` and as `usage.grace_s`.
- **Served** to anyone in `offers`' answer (`end`, the record), to accounts in `usage.ends_at`, and on the status page.
- **What changes at the node:** nothing is cut early. Holds keep their `until`; reads and releases go on until
  `ends_at`. A sudden loss (a disk, a house fire) is covered by the app, not the node: a kept blob on two providers,
  audited now and then (§ 4).

## 10. What falls away from the earlier draft

RF001 (files are Reach: the store is Keep, ST001), RF004 (offsets and a plan-free append: chunks by number with
proofs, ST008–ST009), RF005 (a fetch with a token: a get signed by an account, or unsigned for a public blob), RF006
(a file's lifetime: holds and grace, ST004 and ST010), RF010 (downloads per file: a read allowance per day, ST011),
RF011 (the derived fetch handle, the token, `fetch_id`, `fetch_id_taken`: gone; the id is the content's own). RF002,
RF003, RF007, RF008, RF009 and RF012 carry over as ST015, ST007, ST011, ST012, ST011 and ST013.

## 11. What it shows

- **The owner's status page** (home-node hn3): "Store: on", or "off" or "full"; that bytes move on direct or punched
  links only, and when the node is reached only through public nodes, that friends get blobs from it only once their
  phone is punched to it; the bytes used of the budget, the number of blobs, the largest share any one account holds
  as a fraction (no names, no ids), damaged chunks, reports waiting, and an end notice if one is set.
- **`/metrics`:** bytes and blobs by state, holds by kind (expiring, until released, public), refusals by code and
  reason, bytes read by accounts and by strangers, scrub progress and damaged chunks.
- **`pp-node operator store`:** usage per account, purge an account, list reports, withhold or release a public blob,
  from the shell with the node stopped (as `operator payments`).
- **Logs:** each refusal with its reason, each sweep's and scrub's counts; blob ids, never bytes.

## 12. The form (node-services § 3)

| Part | Answer |
|---|---|
| **Type and cell** | Keep; Keep·self/pair/group/public, by the read rule ([ST001](DECISIONS.md#st001--one-store-service-of-type-keep)) |
| **Admission** | Registration on the relay (invite, NR008); reads by any account in standing; public blobs by anyone |
| **Offer and price** | The relay's offer; the monthly price covers the store, plans by quota (FL006) |
| **Limits** | § 6, each a setting, reported in `offers` (`limits.store`) and `store-list` |
| **Metering and receipts** | None |
| **Retention and expiry** | Each hold's own: until its time, or until released; grace after standing ends (30 days by default) |
| **Privacy statement** | The operator sees which account holds which blob ids, their sizes and times, and which accounts or peers read which ids and when; the bytes as stored, which an app seals unless they are public. Ids of sealed bytes can't be guessed |
| **Durability** | One copy on one disk; every write synced; every read and a scrub each cycle checked against the id; damage told to holders and repaired from any holder's copy |
| **Redundancy** | None on the node; an app keeps what matters on two providers and audits them (a get of a random chunk) |
| **Exit** | Holders list and read their blobs through their grace; the ids are the content's, so another provider takes them unchanged; a signed end notice at least a grace ahead |
| **Abuse and revocation** | Revoke (grace) or purge (at once); public blobs: reports, withholding, stranger caps |
| **Advertising** | `limits.store` and `end` in `offers`; `serving`, `reach` and `usage` in `store-list` |
| **Compatibility** | pp-specs `contracts/relay/`; a new attachment reference version, sent only between updated apps; released apps' wire unchanged |

## 13. Tests

- `BlobTree` against pp-specs' vectors: one chunk, a short last chunk, n a power of two and not, every proof of a
  small tree, a proof that doesn't check.
- `StoreDb`, `RelayStore`, the sweeper on a fake clock: holds and their changes, the quota charged per holder and the
  budget once, the reservation, a hold that needs no upload, pending without progress, standing (active, grace,
  gone, purge, admission without payment), the read allowance and the stranger caps, `anyone_by`, withholding, the
  orphan sweep after a crash.
- `StoreEndpoint` over an in-memory mesh: chunks out of order, a bad chunk refused and the channel kept, a resume
  from `need`, two holders putting one blob, a get with proofs checked, the window, a read timeout, a call on a
  carrier link refused, `blob_not_found` for a stranger on an accounts-only blob.
- Keeping bytes true: a chunk flipped on disk found on read and by the scrubber, `damaged` to holders, repaired by a
  `put`.
- The node lab: a put and a get between two lab clients through one pp-node-plus; a get over a circuit refused; a
  full node refusing.
