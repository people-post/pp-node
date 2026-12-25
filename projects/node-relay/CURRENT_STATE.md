# Node relay — current state

**As of:** 2026-12-01

Design written ([DESIGN.md](DESIGN.md)); NR001–NR011 accepted by Hongwei (NR001 on 2026-11-25; the rest on
2026-11-27, admission and ownership over several rounds). On 2026-11-27 NR001 became two tiers: `pp-node-relay` is
`pp-node-plus`, one build for every add-on service, and the ledger role stays in the core, off unless asked.

- **NR1:** the protocol is drafted in pp-specs `contracts/relay/` ([pp-specs #4](https://github.com/people-post/pp-specs/pull/4),
  ready, waiting for review). Its vectors come with NR3 and NR4.
- **NR2 done** (merged 2026-11-27). A node's services are chosen at compile time
  ([`cmake/PpNodeServices.cmake`](../../cmake/PpNodeServices.cmake)). `pp-node` (preset `node`: `ledger`) and
  `pp-node-plus` (preset `plus`: `ledger`, `relay`) are the two we build; any other set reports `custom`. The relay
  capability (`capabilities/relay/`, `relay::RelayService`) is empty. `/status` carries `edition`, `services` and
  `dormant`. CI's `node-editions` job builds both presets headless and the default node with no service and with each
  alone. It holds the default binary (14 MiB) and its image over `ubuntu:24.04` (18 MiB) to their budgets, measured at
  11.7 and 14.5 MiB on 2026-11-27, and it smoke-tests both images (not pushed).
  [BUILD § Headless mesh node](../../docs/BUILD.md).
- **One node per data folder** (merged 2026-11-27): a node holds `<data dir>/pp-node.lock` for its life, so a
  second process on the folder exits (NR001's "never at once").
- **NR3, first half (the protocol-free part):**
  - Split 2026-11-29 (node-services SV007): the relay role (`capabilities/relay/`, `node.relay.enabled`, off by
    default, Hongwei 2026-11-27) and the mailbox, a service it serves (`capabilities/mailbox/`, `node.mailbox.*`:
    `enabled` (on; runs only on a relay), `retention_days` (7, at most 30), `max_records` (1000), `max_bytes` (16 MiB)
    per account, each with a `PP_NODE_MAILBOX_<KEY>` override;
    [CONFIGURATION § pp-node services](../../docs/CONFIGURATION.md#pp-node-services-node)). `pp-node-plus` is
    `ledger;relay;mailbox`; the mailbox needs the relay role.
  - The mailbox's store (`MailboxStore`, `<profile dir>/mailbox/mailbox.db`): put with dedup by (sender, stream, index key), poll by
    cursor, stream history, clear, delete a mailbox, expiry, usage; full means `busy`, never dropping unread mail
    (*since 2026-12-25, read records make room first: see the mailbox entry below*).
    Metadata is plain in a 0700 folder (Hongwei 2026-11-27).
  - NR001's data-folder rules 2 and 4: the store refuses a newer schema untouched and expires on open; an explicit ask
    for a service the build lacks fails the start (`node.<service>.enabled`, `PP_NODE_<SERVICE>_ENABLED`).
  - The config keeps the `node` section as written (`AppConfig::node`). SQLite is built in headless trees too, linked
    only by pp-node-plus.

- **NR3, the endpoint** (2026-11-30): the relay role serves `/pp/rpc/relay/1.0.0` (`RelayEndpoint`: one call per
  channel, the call on a worker, through pp-cpp-amp's `RequestServer` since v9.8, pp-specs mesh-node-boundary MB004)
  from a router the role and each service add their calls to (`RelayCallRouter`; an op it does not serve, or a frame
  it cannot read, is `relay_upgrade_required`). The
  role starts, the services add their calls, then it serves and advertises. `relay_identity` answers with the
  relay's certificate (`node.relay.certificate`: version 2 with the Amp binding, of this node's key, checked at start;
  none: `relay_identity_unavailable`). The ledger role and the relay each advertise their own protocols through a
  registration they hold while they serve (`MeshHost::AdvertiseProtocols`, pp-cpp-mesh v13.9, pp-specs
  mesh-node-boundary MB003; a combiner of pp-node's, `NodeAppProtocols`, before). pp-cpp-core v0.3.0 (certificate v2,
  grants, the mailbox's signed bytes), pp-specs v1.1.0.

- **NR012, `pp-node operator`** (2026-11-30): `request` (the relay's public keys; its signing key made once, 0600),
  `install` (checked as at start, never lower, whole; `<profile dir>/relay/relay.cert`, the default certificate) and
  `self-certify` (a 1-of-1 operator key outside the data folder, the next certificate). Tried end to end on a fresh
  node: self-certify, then start with `node.relay.enabled`: "relay: certificate 1 of relay:… (served as
  relay_identity)".

- **NR3, the signed-call check** (2026-11-30): `CheckSignedCall` in the relay role, in PROTOCOL.md's order and with
  the HTTPS relay's answers (sign version, audience, fields and area, algorithms, the ±5 min window, the caller's key,
  the signature over bytes built with the relay's PeerId, unknown critical entries); `RelaySignedCallSpec` holds the
  layouts of register, revoke, send, poll_inbox (and watch), stream_history, ack_inbox, clear_inbox and the device
  calls, from pp-cpp-core's builders. Every such case of pp-specs' `relay_sign_vectors.json` answers as the file says,
  at relay a and at relay b. Nothing serves a signed call yet: registration uses it next.

- **NR3, registration and invites** (2026-11-30): the relay role keeps who is registered in
  `<profile dir>/relay/registrations.db` (`RegistrationStore`: challenges, registrations, the owner's revocations) and
  serves `register_start` (a 5-minute challenge), `register` (the signed call; the owner, named by the certificate's
  `owner` entry, without an invite; anyone else with an invite the owner signed, `invite_required` otherwise; 90 days,
  no longer than the invite; KEM binding and account card checked), `revoke`, the owner's `invite-revoke`
  (collect-only, or with `delete_mail` the mailbox's hook) and `account_card` (as the HTTPS relay's
  `users/by-account`). Services check their callers with `Registrations()->Keys()` and ask `TakesMail`.
  `pp-node operator self-certify --owner account:…` names the owner. Without a certificate, or one naming no owner,
  nobody registers.

- **NR3, the mailbox's calls** (2026-11-30): `MailboxCalls` answers as the HTTPS relay's messenger: `send` (a sender
  registered here, or its own key, else `sender_key_required`; the recipient taking mail, else
  `recipient_not_registered` before any signature work; a contact by its grant, `grant_expired` / `invalid_grant`; a
  stranger pays the card's floor, `payment_required`, or fits 10 per pair and 30 per recipient each hour,
  `stranger_quota_exceeded`; a record of at most 128 KiB; a full mailbox `busy`; a duplicate succeeds), `poll_inbox`
  (the HTTPS relay's `c1:<seq>` cursors, at most 100 records, bodies cut past 32 KiB so a page fits one Amp message),
  `ack_inbox` (soft), `clear_inbox`, `stream_history` (its cursor), and the held `watch` (`{op: "mail"}` on new mail,
  `{op: "ping"}` every 30 s). The endpoint holds a held call's channel open (no read timeout; a channel with no request
  in 8 s is closed; at most 8 held per peer and 16384 in all, `rate_limited` past them); the mailbox closes its
  watches when it stops. The owner's `invite-revoke` with `delete_mail` deletes the invitee's mail.

- **NR3, a full mailbox makes room** (2026-12-25, pp-specs `contracts/relay/NODE_RELAY_RECORDS.md` § Offer, accepted
  by Hongwei): `ack_inbox` still deletes nothing (every device polls the same mailbox) but marks the account's records
  up to its cursor read; the mark only rises and never passes the mailbox's last seq. A `send` that would pass
  `max_records`, `max_bytes` or the node's budget first removes the recipient's oldest read records, only as many as
  it needs, and answers `busy` only when they cannot make the room (nothing removed then). The store is schema 2 (the
  read mark); a schema 1 file opens with nothing read.

- **NR3, upkeep** (2026-12-01): the node's mailbox budget (`node.mailbox.max_total_bytes`, 1 GiB; past it `busy`),
  the HTTPS relay's send limits (120 a minute per sender; 120 a minute from one Amp peer for senders not registered
  here; `rate_limited`), expiry every 10 minutes for mail, registrations and challenges (`relay::Periodic`), and
  `/metrics`: `pp_relay_calls_total{op,outcome}`, `pp_relay_registrations`, `pp_mailbox_records`, `pp_mailbox_bytes`,
  `pp_mailbox_accounts`, `pp_mailbox_watches`. **NR3 is done but for the mailbox's load level**, which needs a
  `mailbox` service in pp-cpp-mesh's `ServiceLoad` (pp-node pins pp-cpp-mesh v10.2.0): it comes with that pin's move.

- **Provider receipts: the relay as its owner's registrar** (2026-12-01; pp-specs PROVIDER_RECEIPT.md, node-services
  NS016): pp-cpp-core v0.4.0, pp-specs v1.2.0. With a signing key its certificate certifies (`signing.seed`) and its
  owner's card listing it in `owned_relays`, `register` also answers a receipt (7 days, every service, never past the
  registration), `receipt` renews it and keeps the registration to the new receipt's end, never past an invite that
  admitted it (Hongwei 2026-12-01: the app does not register again after a renewal; `receipt_revoked` once revoked;
  `registrar_unavailable`, 503, while the relay cannot sign), and the owner's `invite-revoke` also issues the receipt
  revoke (answered as `receipt_revoke`, kept 30 days). As a service of its owner, `register` takes a receipt in place of
  an invite (the contract's codes), and `receipt-revoke` takes the owner's revokes from anyone (the body is the record
  itself), ending the account as an invite-revoke does, invite-admitted registrations too (collect-only, mail kept;
  Hongwei 2026-12-01). Without ownership both ways every call answers as before (the transition). Invites use core's
  NR011 codec (the same bytes), and one from a newer app answers `relay_upgrade_required`. `registrations.db` is schema
  2 (from 1 in place).

- **NR4, the app** (from 2026-12-01; the app, pp-cpp-core): the card's `amp_relays` / `delivery` entries (core
  v0.6.0); the app's relay calls over Amp, a node relay's identity checked first (its certificate must serve Amp and
  certify the PeerId dialled), and a held `watch` that keeps its link warm (pp-specs AMP.md: Amp evicts a cold link
  silent 5 s). The node relay link `pp-relay-v1:` (pp-specs LINK.md; Hongwei chose it over a `pp-relay://` URI,
  2026-12-02), registration over Amp and the shared `kRpcRelayProtocolId` (core v0.7.0); `pp-node operator link` prints
  the link. Left: adding our node relay in the app (register, watch and poll, the card's entries), sending by NR009 /
  NR006, invites, and the screens (Kenneth's).

**Open, with defaults until decided:**
- The node-wide budget from `mesh.capacity` (NR007): not a setting yet; NR3's second half, with the load level.
- What `pp-node-plus` shares with `pp-node`: its config (`/etc/pp-node`), data dir, user and ports, so switching a
  node to pp-node-plus keeps them (NR2's packaging). Each add-on's own files go under `<data dir>/<add-on>`
  (`<data dir>/relay` first).
- What an operator may log, for the privacy statement.

**Later, by design (NR011):** offers to anyone, payment through the pricing project, org accounts and delegation.

**Order:** pp-specs first, because the protocol and vectors live there; the edition is built where pp-node is, in
this repository.

**Next:** NR4, the app: adding our node relay, sending first / all, invites; and the mailbox's load level with pp-cpp-mesh's next pin. The relay's store's schema (2) can change freely until pp-node-plus's first release: since home-node hn1 every pp-node release (from the next `vX.Y.Z`) ships pp-node-plus beside pp-node, so a schema change after that release migrates the store. NR5 keeps the app lab and the Pi.
