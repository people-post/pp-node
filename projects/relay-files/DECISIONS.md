# Files on a node relay — decisions

Rationale for [DESIGN.md](DESIGN.md). An entry is **Accepted** when Hongwei agreed it, **Proposed** while it waits for
him. What the relay answers is pp-specs' (`contracts/relay/`); these are how pp-node holds it.

## RF001 — Files are Reach, not Keep

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** The files service's user-facing type is Reach, its cell Move·pair/group·deferred, like the mailbox's.
The node-services catalogue's row changes from Keep to Reach.  
**Rationale:** A file waits on the node to be fetched, a few days and a few times, then goes: it moves a file from one
person to another, as the mailbox moves a message. Keep promises durability, export and redundancy (SV006), which
this service doesn't offer and shouldn't.  
**Alternatives rejected:** Keep, with a durability statement of "none" (the type would promise what the form denies).

## RF002 — A capability and a store of its own

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** Files are a capability of their own (node-services SV007): `node.files.*` in the config,
`<profile dir>/files/` on disk (`files.db`, each file's row; `blobs/`, the sealed bytes, one file each, in a folder
only the node's user can read). It plugs into the relay role as the mailbox does, asking it only whether an account is
registered and its paid time. It shares no code, store or limit with the mailbox.  
**Rationale:** Files and messages differ in size, lifetime and cost (NR010); one state per component, each tested
alone. A node with files off never creates the folder.  
**Alternatives rejected:** the files' rows in `mailbox.db` or `registrations.db` (a schema move on released relays,
and two reasons to change in one store); bytes inside SQLite (a 64 MiB row, and a database that only grows).

## RF003 — Control calls on the relay protocol, bytes on a Bulk protocol of their own

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** `file-start`, `file-complete`, `file-delete` and `file-list` are relay protocol calls
(`/pp/rpc/relay/1.0.0`), their bodies the HTTPS relay's. The bytes go on `/pp/relay-file/1.0.0`, Amp class Bulk, one
held channel per transfer, framed by Amp's message boundaries as the peer blob protocol is (a JSON head message, then
a message of bytes).  
**Rationale:** The relay protocol's channel is control-class JSON, at most 256 KiB a message; a file's bytes need a Bulk
channel. Keeping the JSON calls where they are leaves one router for every relay call, as the HTTPS relay keeps its
JSON calls apart from its uploads and downloads. Amp already delimits messages, so the protocol needs no length prefix
or byte order of its own.  
**Alternatives rejected:** bytes in base64 inside the relay protocol's JSON (a third larger, and 256 KiB at most); one
channel per part (a channel open per part, each against the node's per-peer open budget); a length-prefixed head and
bytes in one message (a framing of our own where Amp's suffices).

## RF004 — The HTTPS relay's calls, made smaller; bytes by offset

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** Over Amp the calls are `file-start`, `file-put`, `file-complete`, `file-get`, `file-delete` and
`file-list`. `file-put` and `file-get` are each one signed open (new domains `relay-file-put` over account_id, blob_id,
fetch_id and timestamp; `relay-file-get` over account_id, fetch_id and timestamp), then chunks by offset (1 MiB, at most
4 unanswered, paced by the answers). The node appends, answers each chunk with `received_bytes` once it is written and
synced (`fdatasync`), and answers the open with it, which is where a resume starts. A new `file-put` open for a file
replaces one still held. `file-status`, the part plan and the unsigned download stay HTTPS-only.  
**Rationale:** The smallest set that serves a chat attachment, plus `file-list`, which the app's quota recovery uses and
which reports the limits. One signature per transfer; the node holds no plan, only how many bytes it has written; the
resume state lives with the side that wrote the bytes, and a synced write means a power cut never leaves
`received_bytes` claiming bytes the disk lost (the node copy can be a reader's only one). 1 MiB chunks suit a phone's
uplink and lose little on a break. Both transports meet at the app's file client (upload a file → a reference; fetch a
reference → bytes).  
**Alternatives rejected:** the HTTPS part plan over Amp (a plan on the node and a signature per part); 4 MiB parts (at
Amp's message limit, about 6 s a part on a phone's uplink, and 4 MiB redone on every break).

## RF005 — A fetch is signed by a registered account and carries the token

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** `file-get`'s open is signed by the fetching account (any of its devices), which must be registered on
the node, names the `fetch_id` and carries the token, taken only if it hashes to the `fetch_id` (RF011). The checks
run in order: the signature, the registration (`not_registered`), the link (RF008), then the `fetch_id` and the
token. A wrong token, an unknown `fetch_id` and a file not completed yet are answered as an unknown file
(`BLOB_NOT_FOUND`), so nothing can be probed; a miss reads no file and counts no download.  
**Rationale:** Both people are registered on the node that holds the file, so the node serves its own friends only,
never whoever holds a link; paid time and admission then gate fetches as they gate the mailbox. The node already knows
who sends to whom from the mailbox, so the signature tells it little more. The token keeps a file to those who hold its
key. Asking on a relayed link, or unregistered, learns nothing about a file.  
**Alternatives rejected:** an unsigned fetch by token (a home node serving whoever a link reaches); a fetch by
`blob_id` alone (nothing would tie it to the file's key); answering a miss before the signature (the node would tell
anyone which files it holds).

## RF006 — Registration and paid time gate uploads; a file lives until its keep time, a revoke or the end of paid time

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** Uploading needs the account registered and, on a priced relay, paid time or admission (the owner pays
nothing). A file lives until the first of: its keep time ends; its uploader is revoked; on a priced relay, its
uploader's paid time and admission end. Whether the uploader's devices renew its receipt doesn't matter. The sweeper
deletes what has ended; revoking an invite deletes that account's files at once.  
**Rationale:** The node copy can be a reader's only one: the sending side sends through the node alone where every
reader can get the file there. A sender whose phone is off for a week stops renewing its receipt; its files must not go
with it. Paid time and admission are the price's own clock, so a file uploaded under an admission whose payment never
becomes final still goes when the admission does, and the monthly price covers files (first-loop FL006): nothing to
meter.  
**Alternatives rejected:** a file inside its uploader's registration (a lapsed receipt would take files readers still
need); a file's own paid time (a second clock per file); keeping files after a revoke (a store nobody vouches for).

## RF007 — Its limits are settings, reported to its accounts

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** Every limit is a setting with a default (DESIGN § 5): per file, per account, the node's budget, a disk
reserve, the keep time, downloads, pending uploads and their time. `file-list`'s `usage` reports them to the asking
account, with `serving` and why not, and the reach hint (RF012); nothing is added to `relay-identity`.  
**Rationale:** A Pi and a server differ (NR007). Only registered accounts use files, and `file-list` is theirs, so the
limits reach exactly the people they bind.  
**Alternatives rejected:** the mailbox's limits for files (NR010); the limits in `relay-identity` (the relay's limits
there are a later change of their own).

## RF008 — Files move only on direct or punched links

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** A file transfer moves only on a link that is direct or punched, never one relayed through a circuit,
whichever side's NAT made it so. The client checks the link a transfer would use when it opens; the node checks the
link each call arrives on (Amp's `SnapshotOf(link)`: Direct or Punched is served, Carrier is answered
`files_unavailable` with reason `relayed`), and `file-list`'s `serving` describes the asker's link.  
**Rationale:** A circuit hop is a relay operator's bandwidth, uncounted, whichever end needed it. Deciding by the link,
not by the node's rung, lets a home node that others reach only through public nodes still serve a phone it is punched
to, the common home without a router mapping. The answer is given in the handler, since Amp's admission sees only the
peer and the protocol.  
**Alternatives rejected:** by the node's rung (would deny files to every home without a mapping, for good); a rule on
the Bulk class over circuits (Bulk is other protocols' class too, and the mesh need not know about files).

## RF009 — A budget, a reserve and a reservation at start

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** All files together stay within `node.files.max_total_bytes`, and never use the last
`node.files.disk_reserve_bytes` of free disk. `file-start` reserves its `byte_length` against the account's and the
node's budgets. Past the node's budget or the reserve, `file-start` is answered `files_unavailable` with reason
`full`; a write that fails mid-upload ends that upload with reason `disk`. The HTTPS file calls' codes are kept where
the meaning is the same (`FILE_TOO_LARGE`, `QUOTA_FILE_BYTES`, `QUOTA_PENDING_COUNT`, `BLOB_NOT_FOUND`, …); the new
ones are `files_unavailable`, `bad_offset` and `fetch_id_taken`.  
**Rationale:** A full disk must not stop the mailbox or the node; reserving at start means an upload that began can
finish. A full node answers at once so the app falls back without waiting. One set of code names for both bindings.  
**Alternatives rejected:** checking space per chunk only (an upload refused halfway, its bytes wasted); `busy` (the app
would retry a node that won't empty for days).

## RF010 — Downloads are counted per account per file

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** `node.files.max_downloads` (10) bounds how often one account fetches one file (one `fetch_id`); a download
counts when offset 0 is served. Past it the file answers that account `BLOB_NOT_FOUND`, as the HTTPS relay's one 404.  
**Rationale:** With fetches signed and for registered accounts only, a count per file would only limit a group (six
friends with two devices each pass 10). Per account it still bounds a broken or looping client on a home uplink,
while an account's devices and their retries fit.  
**Alternatives rejected:** per file, as the HTTPS relay (limits groups); none (a looping client spends the owner's
uplink unbounded).

## RF011 — The fetch handle is derived from the file's key; the relay holds no secret

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** A message doesn't change. The sender and every reader derive, per relay, a token from the file's key
(HKDF-SHA256, its info naming the relay's id) and a `fetch_id` from the token (SHA-256), as pp-specs FILES.md § The
fetch handle gives them. `file-put`'s open names the `fetch_id`, which the node keeps with the file; one file per
`fetch_id` on a node, the first holding it until deleted or expired (another is `fetch_id_taken`, 409, which tells the
asking account its own file's `blob_id` and status, and another account nothing; a later open of a `blob_id` with
another `fetch_id` is `invalid_request`). `file-complete` gives no token. `file-get` names the `fetch_id`; the node
takes a token that hashes to it. `file-list`'s rows carry each `fetch_id`.  
**Rationale:** A message's file reference is a fixed record that released apps read; nothing new can travel in it.
The key is already there, so both ends can compute the handle. The node holds no secret at all: it is given the hash
first and sees a token only when a file is fetched. Binding the token to the relay keeps two relays holding one file
from telling, and makes a token one relay saw useless at another. The node computes only the second hash.  
**Alternatives rejected:** a token issued by the node and carried in the message (released apps can't read it); one
token for every relay (copies linkable across relays, a seen token replayable elsewhere); `BLOB_NOT_OWNED` for a taken
`fetch_id` (that means another account's `blob_id`, which the app shows as a failure).

## RF012 — `file-list` says whether everyone can dial the node, as a hint

**Date:** 2026-12-18  
**Status:** Proposed  
**Decision:** `file-list`'s `usage` carries `reach` (`direct`, `punch_only` or `unknown`) and `reach_checked_at` (Unix
ms), from the node's own reachability verdict and the time of the climb that made it. `direct` is a verdict path of
direct or mapped; `punch_only` the relayed rung; `unknown` anything else, read as `punch_only`.  
**Rationale:** A sender sends through the node alone only where every reader can get the file there, and needs to
know whether readers will dial it directly or must punch through. The node can say honestly what its last climb
found, and when; it can't speak for a reader's network, and a mapping dropped silently shows only at the next climb
(at most 30 min). So it is a hint, and the link check at transfer time stays the final word.  
**Alternatives rejected:** the rung in `serving` (that is the asker's link, a different question); no time stamp (a
reader of the hint couldn't judge how old it is).

