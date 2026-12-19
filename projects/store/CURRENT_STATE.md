**2026-12-18:** design accepted (ST001–ST016, and relay-payment RP009–RP011; Hongwei). Building, one pull request with
a commit per PHASES step, on pp-cpp-core v7.10.0 (the blob id, the store's client and records), pp-cpp-crypto v2.2.0
and pp-specs v1.8.0, pinned first. Hongwei set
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

1. **The store's state:** the capability `store` (`include/node/store/`, `src/store/`, `pp::node_store`; not yet a
   service a binary runs). `StoreDb` (`store.db`: blobs and which chunks each has, holds, accounts in grace, reads
   per day, withheld blobs; synchronous FULL), `BlobFiles` (each blob's bytes and leaf hashes, a chunk synced before it
   is recorded), `StoreSweeper` (holds past their time, stalled pending blobs, standing settled, unheld blobs and their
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
