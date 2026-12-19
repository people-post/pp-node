**2026-12-18:** design accepted (ST001–ST016, and relay-payment RP009–RP011; Hongwei). Built, steps 0–8, in one pull
request with a commit per PHASES step, on pp-cpp-core v7.10.0 (the blob id, the store's client and records),
pp-cpp-crypto v2.2.0 and pp-specs v1.8.0, pinned first. Hongwei set
files as the first loop's next phase, then the same day settled that files and storage are one store service, some
data permanent and some with expiry, decentralized, not knowing the use. This design replaces an earlier draft,
relay-files (RF001–RF012); DESIGN § 10 says what falls away. It joins the first walk (fl5) only if it is ready first;
the walk doesn't wait for it.

- The contract is pp-specs `contracts/relay/STORE.md` (the calls, the id rule, the refusals) and
  `NODE_RELAY_RECORDS.md` (the end notice, `delete_mail` on a store, `limits`), accepted the same day.
- The work below it is done: the crypto library's streaming SHA-256 (v2.2.0), core's tree code and client calls
  (v7.10.0, `pp_core_blob_id`), pp-specs' vectors (v1.8.0).
- A message changes only between updated apps: a new attachment reference version carries the blob id.

What exists that it builds on:

- **The relay role:** registration, invites and their revoke (NR008), paid time and admission (relay-payment), offers
  and `offer-set` (the end notice is set the same way), the relay protocol's endpoint over Amp (`RelayEndpoint`).
- **The mailbox** (`capabilities/mailbox/`): how a service plugs into the role, its settings and its store.
- **Amp:** the Bulk channel class (`AmpChannelLimits::kMaxBulkFrameBytes`), held channels, and a call's link kind
  (`ServedRequest::link`, `SnapshotOf`); the reachability snapshot's `measured_at` for the reach hint.

## Built

1. **The store's state:** the capability `store` (`include/node/store/`, `src/store/`, `pp::node_store`; a service
   pp-node-plus runs from step 7). `StoreDb` (`store.db`: blobs and which chunks each has, holds, accounts in grace,
   reads per day, withheld blobs; synchronous FULL), `BlobFiles` (each blob's bytes and leaf hashes, a chunk synced
   before it is recorded), `StoreSweeper` (holds past their time, stalled pending blobs, standing settled, unheld blobs and their
   files, an earlier run's files at start). Hashing was not faked: core's tree code came first, so leaves are
   SHA-256 from the start. Standing: the relay says active, stopped or gone; the store keeps the grace (it starts the
   first time an account that keeps something is stopped, ends when it is active again, and a spent grace is not
   given twice; an account that keeps nothing gets none). Strangers' caps of 0 let strangers read nothing. The relay's
   SQLite helper (`node/relay/RelaySqlite.h`) is public now, for the services above the role.
2. **The id:** `BlobFiles::PutChecked` takes a chunk only once it checks against the id with its path (core's
   `CheckBlobChunk`); `ReadProven` serves a chunk only once its bytes hash to the kept leaf, with its path from the
   kept leaves, whose tree is checked against the id the first time the blob is read after a start (a few blobs' leaves
   cached). pp-specs v1.8.0's store vectors pass: the ids, every chunk of the five-MiB blob in any order and served
   with the vector's path, every refused proof for its reason with nothing written.
3. **The calls:** `RelayStore` serves `store-hold`, `store-release`, `store-list` and `store-report` on the relay
   protocol. A signed call is checked in PROTOCOL.md's order. Next the account's standing is settled: gone is
   `not_registered`; in grace it may list, release and shorten or narrow a hold, and nothing else (`read_only`). The
   store keeps an account's key once it is seen active, so a grace outlives the registration. A hold that needs an
   upload is taken only on a direct or punched link (`store_unavailable` `relayed`). A hold of a complete blob needs
   neither an upload nor such a link. `list` carries `usage` (quota, standing, grace, why not serving). The relay
   role tells the standing (`RelayService::StandingOf`: active, admitted, not active) and passes each call's link to
   handlers that ask for it. `store-report` is answered and kept from step 6.
4. **The bytes:** `StoreEndpoint` serves `/pp/relay-store/1.0.0` on an Amp port: Bulk, one held channel per transfer, an
   8 s wait for each next message. A channel's messages are handled one at a time, in order, on the host's workers, and
   its sends go through the io lane. Every JSON message the node sends is a relay protocol answer. A refusal naming a
   chunk (`bad_chunk`, `blob_damaged`) keeps the channel; any other ends the transfer, then closes the channel. A signed
   open is checked as `RelayStore` checks a call (the gate is shared, `StoreGate`): the signature, the standing, then
   the link (direct or punched, read from `SnapshotOf`), then the blob. A `put` needs a hold and an active account. Its
   chunks are checked against the id as they land, written and synced, then recorded. One writer at a time, so two
   holders can put one blob at once. A chunk the node has is answered as taken. A `get` needs standing, or for the
   unsigned open a blob anyone may read; any other blob it can't have is `blob_not_found`. Its chunks are checked
   against the kept leaves before they are sent, and counted against the read allowance (`read_limit` with `retry_at`).
   A withheld blob answers `blob_withheld`, even after its bytes are gone (`StoreDb::IsWithheld`). A peer may have 4
   transfers open, and all peers 32 (a transfer may hold a window of chunks). Over an in-memory mesh with core's own
   client: chunks out of order, a bad chunk refused and the channel kept, a resume from `need`, two holders putting one
   blob at once, a get checked against the id, the gates, the read allowance, a quiet channel closed.
5. **Keeping bytes true:** a chunk is checked against its kept leaf before it is served, and the leaves against the id
   the first time after a start. `StoreScrubber` reads every complete or damaged blob back: its tree read again from
   the disk, then each chunk it has. A run reads about its budget and keeps its place in `store.db`, so a cycle
   resumes after a restart; the next cycle begins one `scrub_days` after the last began (the service paces it, step 7).
   A chunk that fails is read again under the writers' lock (`BlobFiles::Writes`, shared with a put) and marked
   missing: the blob is `damaged` to its holders (`need_count`, `need` at the hold and the put's open), a get of it is
   `blob_damaged` while the others are served, and any holder's put repairs it. A tree that doesn't make the id is
   rebuilt from the bytes. When neither makes it, the chunks where bytes and leaves disagree are marked missing, and
   their puts bring the true leaves. A get that meets such a tree checks it the same way first.
6. **Public blobs and the end:** `anyone` holds within `anyone_by`, the strangers' unsigned get within their caps and
   `blob_withheld` came with steps 3 and 4. `store-report` now keeps a stranger's report of a public blob (any other
   reaches nobody; the answer is `{}` whatever it is), bounded at 16 a peer a day and 1,000 in all, a reason cut at
   280 bytes; withholding a blob answers its reports, and a blob nobody holds takes them with it. The owner's
   `invite-revoke` with `delete_mail` 1 ends the invitee's holds and its grace at once (`RelayStore::FollowRevokes`;
   the revoke hook takes one listener per service now); with 0 the registration is collect-only, which the relay now
   calls not active, so the grace starts. Around it, in the relay role (relay-payment RP009–RP011): `offers` answers
   `payment_networks`, `limits` (`grace_s` from `node.relay.grace_days`, the mailbox's while it runs, the store's
   while it is on: `OfferedStoreLimits`) and the end notice; `end-set` takes the owner's notice (at least `grace_s`
   ahead, newer than the one held, kept in `payments.db`; `ends_at` 0 withdraws it); `offer-set` refuses an offer
   promising more than the mailbox enforces, with `body.limits`, and takes a price only once the ledger says its
   `pay_to` account exists; every `payment_unavailable` carries `body.reason`. The store service (step 7) sets
   `limits.store` and `usage.ends_at` (`RelayService::EndsAt`).
7. **Operators:** `store` is a service pp-node-plus runs (the `plus` preset is `ledger;relay;mailbox;store`; CI's
   service sets and the image smoke check include it). `StoreSettings` reads `node.store.*` (each key with a
   `PP_NODE_STORE_<KEY>` override; on by default, it runs only on a relay). `StoreService` starts after the mailbox:
   it opens the state, takes an earlier run's stray files, starts the endpoint, then adds the calls and follows
   revokes, advertises `/pp/relay-store/1.0.0`, and sets `limits.store` in the relay's offers answer. It sweeps every
   10 minutes and at start, and the scrubber reads `scrub_bytes_per_s` for 10 s at a time, a cycle every
   `scrub_days`. `usage.reach` is the mesh's reachability verdict (direct or mapped: `direct`, through a public node:
   `punch_only`), read at most every 10 s, with when it was measured. It stops in reverse, before the mailbox.
   `/metrics` adds `pp_store_*` (blobs by state, bytes, full, holds by kind, public holds, damaged chunks, reports,
   reads today by accounts and strangers, transfers, the scrubber's cycle and counts). The owner's status page has a
   "Store" line (on, off or full; bytes of the budget; the largest share one account keeps, no names; that bytes move
   only on direct or punched links, and when the node is reached only through public nodes that friends get files
   once their phone is punched to it; damaged pieces; reports waiting), `/status` a `store` object, and an "Ending"
   line and `ends_at` once the owner gave an end notice. `pp-node-plus operator store`, with the node stopped: a
   summary, `accounts [--account]`, `purge`, `reports`, `dismiss`, `withhold [--delete]` (the holds end and the bytes
   go; the mark stays) and `unwithhold`. docs: CONFIGURATION.md, METRICS.md, `docs/services/store.md`.
8. **The lab:** node-lab N9 (tools/lab/lab.py `store`) on the real binaries: O puts a four-chunk blob through
   pp-node-plus H and gets it back, every byte matching; I holds it without an upload; a hold past the budget is
   `store_unavailable` `full`; `/status` and `pp_store_*` count the blob once; after a restart O gets it again. Through
   a public node to K (a carrier link), the list is not served and a hold that needs an upload and a get are refused
   `relayed`, K's `/status` says it is reached through a public node and its list says `punch_only`. I's get with the
   OS's default socket buffer passes. The lab client's `store_*` commands are `src/app/tools/lab-client/LabStore.h`.
   On pp-cpp-amp v9.11.0 and pp-cpp-mesh v14.4.0, which fixed what N9 found (a Bulk get into a default-size socket
   stalled; the dial-back told a node behind a NAT it was direct).
