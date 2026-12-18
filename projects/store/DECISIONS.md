# The store on a node relay — decisions

Rationale for [DESIGN.md](DESIGN.md). An entry is **Accepted** when Hongwei agreed it, **Proposed** while it waits for
him; all were accepted 2026-12-18. What the relay answers is pp-specs' (`contracts/relay/`); these are how pp-node holds
it. The model (one store, blobs, holders, a read rule, grace, an end notice) is Hongwei's, 2026-12-18; the entries are
its shapes on pp-node. They replace an earlier draft, relay-files (RF001–RF012, in this design's history; DESIGN § 10).

## ST001 — One store service, of type Keep

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** The node relay serves one store: blobs held by accounts, some until a time, some until released. It
doesn't know what a blob is for. Its type is Keep; its cell Keep·self/pair/group/public by the read rule. Messaging
(attachments held for days) is its first use; personal storage and public posts are later uses of the same calls.
The node-services catalogue's Files row becomes the Store, and the personal store and public hosting rows name it as
where their bytes go.  
**Rationale:** Files and storage are the same service, some data permanent and some with expiry, as cloud stores
have it (Hongwei). One solution that doesn't know the scenario has one set of limits, one durability statement and
one contract; a service per scenario would repeat each. Keep fits: it states durability and an end (SV006).  
**Alternatives rejected:** a files service of type Reach (a second store for the first permanent use);
separate stores per use (the same bytes, three sets of rules).

## ST002 — The node stores blobs, immutable opaque bytes

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** A blob is bytes that never change, named by their hash. The node never knows or asks whether they are
sealed. Names, folders, versions and keys are an app's records that point at blobs.  
**Rationale:** Immutable bytes named by content can be checked by anyone, copied between providers unchanged, held by
many, and cached without asking who wrote them. What a file means is the app's, and changes with it.  
**Alternatives rejected:** files with names on the node (a file system to keep consistent, and the node learns
names); mutable blobs (no checkable id; every copy a question).

## ST003 — A blob is named by a tree hash of its bytes in 1 MiB chunks

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** leaf = SHA-256(00 ‖ chunk), inner = SHA-256(01 ‖ left ‖ right), the tree's shape as RFC 6962, id = 01 ‖
SHA-256(02 ‖ u64 big-endian byte_length ‖ root), 33 bytes, as text `blob:` and base64url without padding. Chunks are 1
MiB, the last shorter. A chunk's proof is its RFC 6962 audit path. The first byte names the scheme. An empty blob has an
id but isn't held. The code lives in a lower library both sides use (a narrow target over a streaming SHA-256), with
pp-specs' vectors; its owner confirmed the bytes.  
**Rationale:** Any chunk checks against the id alone, so a node takes and serves chunks one at a time, a reader trusts
no provider, and an audit is one chunk. Domain bytes keep leaves, inner nodes and the id apart; the length in the id
fixes the tree's shape. RFC 6962's shape is known and has libraries. 1 MiB is the transfer's chunk too: one hash per
message, 32 bytes of tree per MiB.  
**Alternatives rejected:** a flat SHA-256 (nothing is checked until the end, and a bad byte costs the whole blob);
a different chunk for the tree and the transfer (a chunk could no longer be checked alone); BLAKE3 (fast, but not in
the crypto library yet and less common in other stacks; a later scheme byte can bring it).

## ST004 — Accounts hold blobs; a blob lives while anyone holds it

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** An account holds a blob with `until` (a time, or 0: until released) against its quota. A blob with no
hold is deleted. A hold of a blob the node has whole needs no upload. Each holder is charged the blob's full length;
the node's budget counts it once.  
**Rationale:** Holders instead of an owner let a group, a sender and its readers, or two of one person's devices keep
one copy, and let a blob outlive the account that put it while others need it. Charging every holder the whole length
keeps a quota predictable and tells nobody that someone else holds the same bytes.  
**Alternatives rejected:** one owner per blob (a reader can't keep what it relies on); splitting the charge among
holders (a quota that moves when strangers come and go, and a side channel on who holds what).

## ST005 — A read rule per hold: the relay's accounts, or anyone

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** A hold says `read`: `accounts` (any account in standing on this relay may read the blob; the default) or
`anyone` (any peer, unsigned). A blob is public while one of its live holds says `anyone`. The node setting
`anyone_by` says who may hold with `anyone`: `nobody` (default), `owner`, `accounts`.  
**Rationale:** One rule covers attachments, a person's own files and public posts, and is in the contract from the
start, so public posts need no second store. Knowing an id is the read right among accounts: an app seals what isn't
public, and the id of sealed bytes can't be guessed. An account that marks a blob it can read as public could as well
have put the bytes again as its own public blob, so the rule gives it nothing new.  
**Alternatives rejected:** a per-blob access list (the node would keep who may read what, per blob); reads only by
holders (a friend would have to hold every attachment it fetches).

## ST006 — Duties come with `anyone` holds

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** For public blobs: `store-report` lets anyone report one (bounded per peer per day); the operator may
withhold one (reads and new holds answer `blob_withheld`, holders see `state: withheld`; the bytes may be deleted too,
the answer stays `blob_withheld`); strangers' reads are capped per peer and all together per day. Blobs that aren't
public get none of these: the node doesn't look into them, and purging an account is the tool for abuse there.  
**Rationale:** Publishing to strangers brings a host's duties: notice, a way to act, bounded bandwidth. Saying
`blob_withheld`, not `blob_not_found`, tells holders it was the operator, so they can move or contest it. A private
blob's holders are the relay's own accounts, answerable through their invites.  
**Alternatives rejected:** duties on every blob (the node would inspect people's private bytes); no withholding (an
operator could only purge whole accounts, or shut the store).

## ST007 — Control calls on the relay protocol, bytes on a Bulk protocol of their own

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** `store-hold`, `store-release`, `store-list` and `store-report` are relay protocol calls
(`/pp/rpc/relay/1.0.0`). The bytes go on `/pp/relay-store/1.0.0`, Amp class Bulk, one held channel per transfer,
framed by Amp's message boundaries (a JSON head message, then a message of bytes).  
**Rationale:** The relay protocol's channel is control-class JSON, at most 256 KiB a message; bytes need a
Bulk channel. One router for every relay call; Amp delimits messages, so no framing of our own.  
**Alternatives rejected:** bytes in base64 inside the relay protocol (a third larger); a channel per chunk (an open
per chunk against the per-peer open budget).

## ST008 — Put by chunk number, each chunk with its proof, checked as it lands

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** A `put` open names the blob (the account must hold it) and is answered `need`, the chunk ranges
missing. Each chunk comes as `{ chunk, proof }` and its bytes; the node checks it against the id, writes it at its
place, syncs it (and the tree and the record of what it has), then answers `need_count`. A bad chunk is refused
`bad_chunk` and the channel stays; a chunk the node has is answered without a write. The last chunk completes the
blob: no completing call. Any holder's channel may put any missing chunk, in any order.  
**Rationale:** The id lets every chunk be checked alone, so the node never keeps an unchecked byte, never finds a
mismatch only at the end, and never has to ask for the whole blob again. Resume, repair after damage (ST014) and two
holders uploading one blob are all the same call. Synced before answered: the answer is a promise the disk keeps.  
**Alternatives rejected:** by offset with one hash check at the end (a wrong byte found after the last chunk costs the
whole upload, and the node holds unchecked bytes meanwhile); one writer per blob (a lock to win and lose, for nothing,
since chunks are checked alone); a completing call (one more round trip that says what the last chunk already says).

## ST009 — Get by chunk number, each answer with its proof

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** A `get` open (signed by an account, or unsigned for a public blob) is answered the length and chunk count;
each request `{ chunk }` is answered `{ chunk, proof }` and the bytes, at most 4 unanswered. `blob_not_found` is one
answer for unknown, pending, released, expired, and accounts-only to a stranger.  
**Rationale:** A reader checks every chunk as it comes and trusts no provider. A chunk with its proof is the whole
audit an app needs to know a provider still has a blob: no audit call. One `blob_not_found` keeps strangers from probing
blobs that aren't public.  
**Alternatives rejected:** a separate proof call (two round trips per chunk); an audit call that hashes on the node
(the node could answer without the bytes).

## ST010 — Registration and paid time gate adding; a grace period after standing ends

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** An account is **active** (registered and, on a priced relay, with paid time or admission), **in grace**
(`node.relay.grace_days`, 30 by default, from when it stopped being active: paid time ended, receipts lapsed, revoked),
or **gone**. Active accounts add (hold, extend, put); accounts in grace only get, release, list and shorten (no wider
read rule), and their pending holds end when grace starts; when grace ends, their holds end. An account registered under
an admission whose payment never became final gets no grace. The owner's revoke with `delete_mail` 1 (its bytes
unchanged), or the operator, purges: the holds end at once.  
**Rationale:** A store people keep things in can't drop them the day a payment or a receipt lapses; grace gives time
to pay again or move, as mail providers do. Admission without a final payment paid nothing, so grace there would be
free storage for a failed payment. Purge stays for abuse.  
**Alternatives rejected:** holds tied to registration (a phone off for a week loses what readers
need); grace for every account (a failed payment buys 30 days); deleting on revoke (a friend removed loses their
files with no warning).

## ST011 — One quota for all holds, a read allowance per day, a reservation at hold

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** Every limit is a setting (DESIGN § 6): one quota per account for all holds (the owner's apart), one blob's
size (0: the quota; the only size limit), the node's budget and a disk reserve, the longest hold (0: none), pending
holds and their time without progress, a read allowance per account per day, the grace, who may make public holds, the
strangers' caps, the scrub's cycle and pace. A hold the relay doesn't offer (too long, no end under a limit, `anyone`
where not allowed) is refused `not_offered`, not shortened: the client asks within `usage`. A pending hold reserves its
length against the quota, the budget and the disk above the reserve. `store-list`'s `usage` reports the account's limits
and use; `offers` reports `limits.store` (relay-payment RP009).  
**Rationale:** A Pi and a server differ (NR007). One quota and plans by quota, no metering (FL006). A daily read
allowance bounds a looping client whatever it reads and lets any group fetch, which downloads per file did not do
generically. Reserving at the hold means an upload that began can finish and a full node says so first.  
**Alternatives rejected:** downloads per file (a rule only attachments need); a size limit per use (the store doesn't
know the use); checking space per chunk only (an upload refused halfway).

## ST012 — Bytes move only on direct or punched links

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** A pending `store-hold`, `put` and `get` are served on a Direct or Punched link, and answered
`store_unavailable` reason `relayed` on a Carrier link (Amp's `SnapshotOf(link)`, in the handler). The other calls
are taken on any link. `usage.serving` describes the asker's link.  
**Rationale:** A circuit hop is another operator's bandwidth, uncounted. By the link, not the node's rung, so a home
node without a router mapping still serves a phone it is punched to.  
**Alternatives rejected:** by the node's rung (no store for most homes); a rule on Bulk over circuits (other
protocols use Bulk, and the mesh needn't know about the store).

## ST013 — `store-list` says whether everyone can dial the node, as a hint

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** `usage` carries `reach` (`direct`, `punch_only` or `unknown`, read as `punch_only`) and
`reach_checked_at` (Unix ms), from the node's reachability verdict and the time of the climb that made it.  
**Rationale:** A sender puts a blob on the node alone only where every reader can get it there. The node can say what
its last climb found and when; it can't speak for a reader's network, and the link check at transfer stays final.  
**Alternatives rejected:** the rung in `serving` (that answers the asker's link); no time stamp (a reader couldn't
judge the hint's age).

## ST014 — The node checks its own bytes, and holders repair them

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** The node checks every chunk against the tree before serving it, and a scrubber reads every complete
blob back against its id within `scrub_days`, paced. A chunk that fails is marked missing: the blob is `damaged` to
its holders, a get of that chunk answers `blob_damaged`, other chunks are served, and any holder repairs it with `put`.
Damaged chunks are counted for the operator.  
**Rationale:** A store must notice its own disk errors before a reader or an audit does, and say so to the people
who hold the bytes. Since chunks check alone, repair is an ordinary put of the bad chunks, from anyone who has them.
Checking on read costs a few ms per MiB on a Pi.  
**Alternatives rejected:** no self-check (rot found only by readers, or never); checksums of our own beside the id
(the id already is one); deleting a damaged blob (its good chunks and its holds lost for one bad sector).

## ST015 — A capability and a store of its own

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** The store is a capability of its own (node-services SV007): `node.store.*` in the config,
`<profile dir>/store/` on disk (`store.db` for blobs, holds, standing, reads and withheld blobs; `blobs/` for each
blob's bytes and tree, readable only by the node's user). It asks the relay role only for an account's standing. It
shares no code, store or limit with the mailbox.  
**Rationale:** Blobs and messages differ in size, lifetime and cost (NR010); one state per component, each
tested alone. A node with the store off never creates the folder.  
**Alternatives rejected:** rows in `mailbox.db` or `registrations.db` (two reasons to change in one store); bytes in
SQLite (large rows, a database that only grows).

## ST016 — A provider that stops signs an end notice

**Date:** 2026-12-18  
**Status:** Accepted (Hongwei, 2026-12-18)  
**Decision:** A relay-end record (`end_version` 1, signed by the provider's key; `provider`, `relay_id`, `issued_at`,
`ends_at`, 0 to withdraw, `ext_b64?`) is set by `end-set` with an offer's checks, plus `ends_at` 0 or at least
`node.relay.grace_days` after `issued_at` (the relay's setting, whether or not the store is on). It is served in
`offers`' answer (`end`), in `usage.ends_at`, and on the status page. The node cuts nothing early. It covers the whole
relay. The record's bytes are pp-specs' (`NODE_RELAY_RECORDS.md`).  
**Rationale:** A Keep service states what happens when it stops (SV006): a signed date apps can show and act on, at
least a grace ahead, so people move what they keep. One number for the grace and the shortest notice, so a relay with
the store off still has one, and `offers` reports it (`limits.grace_s`). A sudden loss is the app's to cover (two
providers and audits). In `offers`, so anyone sees it before registering.  
**Alternatives rejected:** an unsigned flag (anyone on the path could fake an end); a notice per service (a relay
that stops stops all of them); no minimum notice (a notice that comes too late to act on).
