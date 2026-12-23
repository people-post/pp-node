# Paying a relay — design

**Status:** Accepted (RP001–RP003, RP005–RP008, [DECISIONS.md](DECISIONS.md), Hongwei 2026-12-17; RP009–RP011,
2026-12-18; RP004 withdrawn); RP001–RP003, RP005–RP011 built ([CURRENT_STATE.md](CURRENT_STATE.md)), order in
[PHASES.md](PHASES.md).  
**Date:** 2026-12-16  
**Builds on:** pp-specs [contracts/relay/PAYMENT.md](https://github.com/people-post/pp-specs/blob/main/contracts/relay/PAYMENT.md)
(first-loop FL002, FL011) and [NODE_RELAY_RECORDS.md § Offer](https://github.com/people-post/pp-specs/blob/main/contracts/relay/NODE_RELAY_RECORDS.md#offer);
[node-relay](../node-relay/DECISIONS.md) NR008 (admission by invite), NR011 (the owner's offer); pp-ledger's transfers
read (`TX_TO_ACCOUNT`, its `docs/contracts/SERVICE_API.md` and `WIRE_SCHEMA.md` § Transfers to an account).

This project is the relay's side of paying a relay (pp-specs first-loop phase fl4): it serves the owner's offer, makes
quotes, watches the ledger for the transfers that pay them, keeps each account's paid time, and lets an account in
only with paid time when the relay has a price. The contract says what the relay answers; this design says how pp-node
holds it. It ends when a friend's registration is extended once the payment is final, and refused without it.

---

## 1. What a priced relay adds

A relay with no offer, or an offer whose price is 0, is free and behaves as today. Once its owner gives it an offer
with a price:

- **`offers`** answers that offer; **`offer-set`** replaces it with a newer one the owner signed.
- **`pay-quote`** gives an account a quote (where to pay, how much, a reference, until when) or its status.
- **The watcher** reads the ledger's final transfers to the offer's `pay_to` and credits each quote paid in full.
- **Paid time** is one more condition on `register` and on the receipt's renewal (`payment_required` without it); a
  receipt never ends past it. The owner pays nothing.
- **`payment_unavailable`** answers the quote while the relay can't take payment: no card or setting for the offer's
  network, no ledger node answering, another network or genesis than the card's, a history in doubt, or a `pay_to`
  account that doesn't exist.

## 2. The parts

Each part holds one state and is tested alone ([RP001](DECISIONS.md#rp001--four-parts-one-store-of-their-own)).

| Part | Holds | Calls |
|------|-------|-------|
| `PaymentStore` | `<profile dir>/relay/payments.db`: the offers, the quotes, the counted transfers, the paid time, the watcher's cursors | — |
| `RelayOffers` | The offer in force, per `who` | `offers`, `offer-set` |
| `PaymentWatcher` | Whether the relay can take payment now, and why not | — (its thread reads the ledger) |
| `RelayPayments` | Nothing of its own: quotes and paid time are the store's | `pay-quote`; the paid-time check `RelayRegistrations` asks |

`RelayService` builds them on a relay with a certificate naming its owner, beside `RelayRegistrations`, and stops the
watcher before the mesh.

**Where the ledger is read.** pp-ledger's types stay in the ledger capability, which the relay doesn't build on: it
reads the network cards (`ReadNetworkCards`) and follows a network through pp-ledger's client on the node's Amp,
checking every answer (`CheckedLedger`, RP012), in plain types. The relay reads through its own `PaymentLedger`, and the node app joins the two.
So a node built with the relay but without the ledger capability takes no priced offer (`payment_unavailable`);
pp-node-plus, the edition we ship with the relay, has the ledger too.

### The offer

- `offers` answers `{"schema_version":1,"offers":[…]}`: at most one offer per `who`, `[]` on a free relay. The offer's
  JSON is kept as received and served as it is.
- `offer-set` (over Amp only) takes the offer as [NODE_RELAY_RECORDS § Giving a relay its offer](https://github.com/people-post/pp-specs/blob/main/contracts/relay/NODE_RELAY_RECORDS.md#giving-a-relay-its-offer)
  says, checking in its order (a check that names no code refuses with `invalid_request`):
  1. the node holds its owner's key ([RP002](DECISIONS.md#rp002--the-offer-is-checked-against-the-owners-key-as-the-node-holds-it)):
     the claiming account's, kept at the claim, else the owner's as registered here (`invalid_request`, saying so);
  2. the record's version and signature algorithm (unknown: `relay_upgrade_required`);
  3. the record and its signature, then its critical entries (unknown: `relay_upgrade_required`);
  4. this relay's id, and its owner as the provider;
  5. `who` is `friends` (an offer to anyone: `invalid_request`);
  6. `issued_at` at most 5 minutes ahead;
  7. a priced offer is payable: `currency` `pp_credit`, `period` `month`, a well-formed `pay_to`, and a price at most
     ⌊(2⁶⁴−1)/12⌋;
  8. the offer already held (the same record, its signature too; the same terms signed again are another record, an
     ML-DSA signature being randomised, so an app that retries resends the JSON it sent): taken again, `{}`;
  9. not newer than the one held for that `who`: `invalid_request`;
  10. a priced offer's network is one the relay can read, a card or the settings
      ([RP003](DECISIONS.md#rp003--the-ledger-network-comes-from-a-network-card-or-the-settings)), else
      `payment_unavailable`; a ledger node only out of reach does not refuse it;
  11. taken: `{}`.
- Steps 2 to 10 are pp-cpp-core's `ReceiveRelayOfferSet`; the relay gives it the offers it holds and the ids of the
  ledger networks it has a card or settings for.

### The quote

- References are 16 bytes from the system's secure random source, written as the contract says (`pp-pay/1:` + 22
  base64url characters).
- A quote lasts 24 hours by default (`node.relay.payment_quote_hours`, 1 to 168). Bounds: 4 kept references per account
  (the contract's), 10,000 relay-wide (`busy` past either).
- A quote records what it said (`network`, `pay_to`, `amount`, `periods`) and the `issued_at` of the offer it was made
  under, so "made under the offer now in force" is a comparison, and a quote keeps its terms after a new offer.
- A reference is kept until 7 days after `expires_at`, credited or not (a credited one answers the status), then
  dropped with its counted transfers' rows ([RP005](DECISIONS.md#rp005--counted-transfers-are-kept-as-long-as-their-reference)).

### The watcher

- One thread. It reads only while a kept reference is open (pending and not dropped), every 20 seconds, and once at
  start; idle, it reads nothing. One exception: a network a quote or `offer-set` was refused on because its ledger
  was catching up is followed (its status only, nothing counted or kept) until it is read up, or for 5 minutes after
  the last such refusal, so the payer's next try finds it read.
- **Ledger network:** the offer's `pay_to` network, learnt from its card (pp-ledger's `pp-ledger-network-card` v1:
  `networkId`, genesis hash, nodes), read with pp-ledger's library. Sources, in order: the settings
  `node.relay.payment_network`, `node.relay.payment_ledger` and `node.relay.payment_genesis`, then the cards in
  `node.relay.payment_networks`
  ([RP003](DECISIONS.md#rp003--the-ledger-network-comes-from-a-network-card-or-the-settings)). The watcher reads the
  card's nodes with pp-ledger's client over this node's own Amp, as the ledger role does. Neither: the relay can't take
  payment on that network.
- **No pin of its own:** the network's id and genesis are the card's. A page with another network or genesis stops
  the watcher until a person looks.
- **The cursor** is per (network, `pay_to`). The quote call reads the checked final height + 1 (RP012) before it makes
  a quote (an empty page whose `nextHeight` and `lastHash` are the cursor) and keeps it with the quote in one
  transaction, unless that account has a cursor already; a ledger it can't read then means no quote. So no transfer
  to a new reference can be final before the cursor. The cursor is dropped when no reference to that account is open ([RP006](DECISIONS.md#rp006--the-watcher-reads-from-the-first-open-reference-on-and-forgets-when-none-is-open)).
  Each page is checked for `rewound`; a rewind stops crediting (a history in doubt) and is logged for a
  person.
- **Counting** is the contract's § What the relay counts: `T_DEFAULT` (type 0), token 0, `meta` equal to a kept
  reference byte for byte, `(height, index)` not counted before on this network and genesis; `amount` adds up, `fee`
  is the payer's. The quote is credited once when the sum reaches its `amount`: paid time moves to
  `max(now, paid_until) + periods × 30 days`, in the same store transaction as the counted rows and the cursor.
- **Unavailable** when: no card or setting for the network; no node answers (after 3 failed reads in a row); another
  network or genesis than the card's; a history in doubt (a rewind below a cursor, or the node's status says so:
  equivocation, a takeover under way); the offer's `pay_to` missing on the ledger (checked when a quote is made: no
  account, no quote; the offer itself is taken, as the contract's `offer-set` asks only for a readable network).
  Each has a reason the status page and the log show. Every read checks again: a network is unavailable only while a
  reason holds, and one with nothing open has no state. A rewind below a cursor holds until a person moves the cursor
  (`pp-node operator payments`, step 5).

### Paid time and admission

- `RelayRegistrations` takes a paid-time check (`SetPaidTime`, a function `RelayPayments` gives; it answers none
  while the relay is free). On a priced
  relay, `register` and `receipt` from any account but the owner need `paid_until` after now, else `payment_required`
  (402). A registration's end, and a receipt's, is at most `paid_until`.
- **Admitted before it is final** (pp-specs FL012, PAYMENT.md § Admitted before it is final): after each read of the
  final blocks, the watcher reads on to the ledger's tip (pp-ledger's version 2 read, `throughTip`, lib-v4.5.0) from
  the final cursor, never moving it. Transfers there that meet the counting's conditions (type, token, a kept
  reference) are *seen*, summed per reference, each reference with the newest `finalAt` among its seen blocks. While
  received + seen ≥ amount, the account is admitted until that `finalAt` + 1 h: the paid-time check takes the later of
  paid time and admission, so a registration or receipt made under admission ends by then. Nothing is credited on
  sight; the credit comes when the block is final, and moves the transfer from seen to received. Seen transfers are
  read again each time, so a dropped block (or a `rewound` tail) needs no undoing, and a resend in a later block takes
  that block's `finalAt` ([RP008](DECISIONS.md#rp008--seen-transfers-are-kept-in-memory-and-read-again-each-time)).
  A ledger node that refuses the read through the tip admits nobody early; the log says so once.
- The quote's answer carries `seen` and `admitted_until` on a pending or kept-ended quote (`admitted_until` only while
  admitted), as pp-cpp-core v7.8.0 writes them.
- A relay that becomes priced keeps today's registrations until their next receipt renewal, as the contract says
  (§ Pricing a relay that already has friends): nothing is ended at `offer-set`.
- `periods` 0 (the status) answers `free` on a free relay and for the owner; `none` with no kept quote; else the newest
  kept quote's state.

### What the relay checks itself (RP012)

[RP012](DECISIONS.md#rp012--a-transfer-counts-only-if-this-node-checked-it): the watcher reads through the ledger
capability's `CheckedLedger`, which uses pp-ledger's client checks as a wallet runs them. No reading of a node's
answers is left.

- **The authority.**
  - Block 0 from a card node, checked (`checkGenesis`) against the card's genesis hash, once per network and process.
  - With each tip, the node's authority proof up to it, replayed from block 0 (`authorityAt`), so a newer certificate
    or config is in it once its admin signatures check. A certificate the node holds out of band is taken when it
    checks (`acceptOutOfBand`).
  - Every tip of a read is bounded (`setSeenCertificate`) by the highest certificate among the one the relay holds
    and those every node in that read showed, and a tip of a lower generation than the highest verified in the read
    is refused. So a node can't leave a newer certificate out of its proof to have a superseded key's tip taken,
    even on the first read after a key change.
  - The highest certificate a read shows is held whether or not that read takes a tip: a certificate checks on its
    own, so one a node showed beside tips that were all refused still bounds the reads that don't ask that node.
  - A rotation's certificate (no cutover), held before a block commits it, is bounded by the lowest tip of its own
    generation any read showed (pp-ledger B038): a node's `STATUS.generationTip` and the tips themselves all count,
    each taken once it is of that generation and signed by the certificate's key (the block it names is not checked).
    The lowest is handed to every trail that holds the certificate out of band (`acceptGenerationTip`), which then
    refuses an older generation's tip at its height and above; one a trail refuses is simply not taken. It goes with
    its certificate. At one generation, a takeover's certificate (with a cutover) replaces a rotation's held out of
    band (B039, `AuthorityTrail::replaces`); once a verified tip has that generation, the chain's stands.
  - The highest certificate and the lowest tip of its generation are kept across starts, in the relay folder's
    `ledger-certificates/`, one file a network (`<network id in hex>.kept`, a versioned format of the reader's own,
    written whole, read only up to 256 KiB). The file is input like any other: after a start, the first authority a
    node shows checks the certificate as one that node held out of band (`acceptOutOfBand`), or finds it again in its
    proof, and the tip is taken as one a node shows once its certificate is held. One that doesn't read or check is
    dropped and said, never a stop: a bad file can't keep the relay from its ledger.
  - The file never goes down: while the certificate kept before the start is not taken yet and is above the one held,
    nothing is written over it (a read whose nodes all refuse it, say their proofs stop short of the admin set that
    signed it, still holds the lower one, in memory). Writes resume once a node takes it or a certificate of its
    generation or above is held. Chosen over keeping both in the file: the lower one, when it is the chain's, is in
    every node's proof again after a start, and the cost, a kept certificate that never checks again holding the file
    as it is until its generation is reached, bounds nothing wrongly.
  - The rotation's fresh start is closed for a relay given the certificate (kept from an earlier run, or shown by an
    upstream) and a tip of its generation; open otherwise, see pp-ledger's BEACON_AUTHORITY § Certificates out of
    band. A relay started with nothing kept, every node it asks leaving the certificate out of its proof and the
    retired key signing a higher tip, takes that tip, as a fresh wallet would. A kept certificate checks only under an
    authority that reaches the admin set that signed it; it is tried under each node's in every read until one takes
    it. The file has one slot: while a later certificate is held before its commit, it holds only that one, so after a
    start the generation before the one in force is bounded only once a node shows the chain (the tip that bounded it
    went with the certificate replaced). Narrow (a key two generations back, a rotation pending, a start, and nodes
    that leave the chain out); stated, not built.
  - An operator hands a certificate to a relay that never met it: pp-ledger's operators publish each one (`.ppcert`)
    beside the network card, and `pp-node operator ledger-certificate <file>` (a `.ppcert` or the packed record)
    puts it in the network's kept file as a read that held it would (`CheckedLedger::KeptWith`). Only for a network
    the relay reads (a card, or its settings, found as a start finds them); the file is named by the network id in
    hex, so the id a certificate claims names no other path. It is input like
    the kept file: the next read checks it, and it bounds nothing until one takes it. It follows the file's rule: never
    over a certificate it doesn't supersede, the same one leaves the file and its tip as they are, and another drops
    the tip that went with the one it replaces. Since the claim is unchecked and may replace a certificate a read
    checked, the command says what it replaces (generation, rotation or takeover, and the tip that goes) and keeps the
    replaced file beside it (`<hex>.kept.replaced`, one copy): if no read takes the new one, the operator puts that
    back or removes the file. What the file says reaches the terminal through common's outside-text cleaning. It runs with the node stopped (the data folder's lock refuses it
    otherwise), since a running relay writes the file from what it holds. It doesn't settle the open item above: a
    relay nobody hands the certificate to is where it was.
- **Each read:**
  - The beacon state from the current node and, when the card names more than one, from the next in turn. Each
    signed tip is verified (`AuthorityTrail::verifyTip`), and the higher verified tip is taken.
  - A read that brings nothing newer moves on by one node, so on a card of three or more, two nodes that stopped
    advancing don't keep the others from being asked.
  - Two verified tips at one height with different hashes are equivocation evidence the relay holds itself: the
    history is in doubt, and the relay stops. That evidence is in memory only: a restart clears it, and the relay
    stops again as soon as it reads the two tips again.
  - The blocks from the cursor up to that tip, each fetched once. `checkBlocksUnderTip` checks them, the lowest must
    link to the cursor's hash, and each body is checked against its `txRoot`. A block that fails is that node's fault:
    the relay goes to the next node and counts nothing from it.
- **Final:**
  - The final block is FN009's over the held headers: the relay keeps no headers, so it applies `finalUnderTip`'s
    comparison to its held entries, and a test on pp-ledger's test chain holds the two equal.
  - The beacon's signed statement of the final block (pp-ledger FN010), when a node serves one beside the tip, is
    checked against the tip and the key in force (`finalOfTip`) and then against that block: the same rule, so they
    name the same block (height, slot and hash), and the final block is then stated.
    - A statement that doesn't verify is the serving node's fault: it is dropped, said, and the headers' block taken.
    - One the key signed that names another block is a fault of the beacon's key: refused, logged once a generation
      for whoever holds the key, counted (`pp_relay_pay_final_statement_refused_total{network}`), and the headers'
      block taken. As pp-ledger's relays treat it: not a halt.
    - With none served (an older network, or a relay that has not caught up), FN009 stands alone; "none served" is
      never "none final".
  - The cursor moves to the final block. For each block above it, the relay holds only its hash, its `finalAt` and its
    seen rows.
  - The relay never uses a node's `finalizedHeight`, `rewound` or doubt flags.
- **Counting and admission** read the checked records: final blocks count (§ What the relay counts), and blocks above
  them under the verified tip are seen (RP008).
  - Without a statement, the relay holds the run from the last final block it read up to the tip, an entry per
    block (hash, `finalAt`, the transfers to the accounts it reads): some 230 bytes each, so a day's run (about
    12,300 blocks at 7 s) is about 3 MB.
  - A transfer's `meta` over 64 bytes is not held (a reference is 31): such a transfer is never a reference.
  - A long run (a first start, a stop of days) is read up to 2,000 blocks or 15 seconds a read, from the tip down to
    the held blocks; nothing counts from it until it all links. Meanwhile the network stays available (it is no
    failure), a new quote is refused `payment_unavailable` (`ledger_unreachable`, "try again shortly"), and what was
    seen stands.
  - A quote or `offer-set` (a person waits) only glances, and each of its ledger calls waits at most a second for a
    read under way: the status, read for at most a second (a short run since the last read is read there); the
    `pay_to` proof, only while no long run is under way; and the new cursor, the final block's height + 1 and its
    held hash, with no block fetched and no transfer read. The account's transfers are first read by the watcher's
    next pass, which reads down to the cursor's block again if it was dropped meanwhile. A longer run is the
    watcher's, on its own thread (above); the call says "try again shortly".
    - The second bounds the wait and the walk, not a request: against nodes that don't answer, a quote takes as long
      as its requests' timeouts (5 s each): up to two nodes' beacon state, tip block and authority proof for the
      status, and a proof and a block from each node for `pay_to`. Bounded, but tens of seconds on a bad card.
  - Reading the blocks below the held ones for an account asked for the first time, the held blocks are scanned for
    it first, so each block is fetched once.
  - A cursor further down than the held run (a relay restarted after a stop) is read down to in the same parts. The
    blocks read for it stay held, under the final block, while any read asked for that block in the last 5 minutes
    (several watcher passes), so a new tip doesn't drop them before the cursor passes. Each block asked for is kept
    on its own: a quote's read of the same account, from the final block up, never shortens the watcher's.
  - A catch-up that makes no progress over 5 reads in a row is a failure (`ledger_unreachable`, saying what it was
    reading), not a catch-up for ever.
  - The status a metrics scrape reads is the last pass's, so a long read never holds it up. At the node's stop the
    ledger readers close before the relay stops: a read under way ends at its next block and later ones fail at once,
    so the watcher's last pass doesn't run out its budgets.
- **The `pay_to` account** (RP011, and each quote): the relay reads its proof (`fetchAccountProof`, `checkAccountProof`)
  against the state root of a block checked under the verified tip.
  - A node that answers without a proof that checks, or with a proof of a block 30 slots or more under the verified
    tip, counts as not answering, and the next node is asked.
  - With none left, `offer-set` is refused `payment_unavailable` (`ledger_unreachable`) as today, and the owner tries
    again.
- **A slow node.** The relay can't make a node serve a new tip, but it notices one that doesn't:
  - *Behind:* a node whose verified tip is 30 slots or more below the highest the relay verified from the card is
    skipped for that read and logged once. `pp_relay_pay_ledger_behind_total{network}` counts it.
  - *Stale:* the newest verified tip's slot started longer ago than the network's heartbeat interval plus 10 minutes.
    The interval is `heartbeatSlots`, from block 0's config and any later `T_CONFIG` the relay reads.
    - The network is then unavailable (`ledger_unreachable`, "no ledger node shows a signed tip newer than …").
    - A payer's `pay-quote` and the owner's status page say so.
    - `pp_relay_pay_network_available{network}` is 0, and `pp_relay_pay_tip_age_seconds{network}` shows the age.
    - A network with no heartbeat (`heartbeatSlots` 0) has only the comparison between nodes: a stale tip can't be
      told from a quiet one there, so the relay admits nobody early on it (counting goes on).
  - With one node on the card, or with every node behind together, a hold-back shows only as the stale bound. The
    card is the operator's, and a second node is the remedy.
- **Still on a node's word, and why:**
  - *That no newer tip exists:* covered by the comparison and the stale bound above.
  - *That there is no equivocation evidence:* a node can keep it back. Three things limit that:
    - the relay links every block to the cursor it holds, so a branch below the cursor is refused;
    - tips from two card nodes are compared;
    - a fork needs the beacon's key to sign twice, a fault across the whole network, and the relay stops as soon as it
      holds the evidence.
  - *A newer beacon certificate:* a node that keeps one back makes newer tips fail `verifyTip`, which shows as stale.
- **Cost.** These are estimates; the build measures them on pp-ledger's test chain.
  - Each read (every 20 s while a reference is open): one or two beacon-state reads and their signature checks, plus
    the blocks new since the last read. That is at most one per 7 s slot, each a header hash, a `txRoot` hash and a
    scan of its records. One pass serves every `pay_to` on the network.
  - At start: block 0, an authority proof, and the run from the tip down to the final block. With a statement, it is
    only from the cursor up to the final block.
  - Held: a hash, a `finalAt` and the seen rows per block above the final one, some 12,300 at a day's finality bound.
  - Idle: an empty block measured 3,647 bytes on pp-ledger's test chain, so an idle chain with the default heartbeat
    (FN011, about 5 minutes) is about 1 MB a day.
  - A busy network will later want a proven list of an account's transfers (a later pp-ledger decision, a format
    change), not needed now.
- **From pp-ledger:** lib-v7.5.0 (pinned) has the public check of a block's records against its `txRoot`, FN009,
  FN010's statement (`finalOfTip`), and the filter `TX_TO_ACCOUNT` uses as a library function (`ClientVerify.h`), so
  the relay counts what a node would. Still to come: a read of several blocks in one request.
- **A quiet network.** A block turns final only when a later tip lands past its `finalAt`: the next heartbeat, or
  the next transaction. Admission keeps its rule (until `finalAt` + 1 h, RP008), so it doesn't come to depend on how
  quiet a network is.
  - The heartbeat is the answer: pp-ledger FN011 starts new networks with one of about 5 minutes. The
    credit then waits at most a heartbeat past finality, and the stale bound above is some 15 minutes.
  - On a network whose heartbeat is longer than an hour (admission's margin), the relay admits nobody early:
    `payment_unavailable` for early admission only, with the reason. Counting goes on.
  - The other answer, the beacon signing a statement as of a slot without a block, is not pp-ledger's proposal.

## 3. Settings and operators

| Setting | Default | What |
|---------|---------|------|
| `node.relay.payment_network` | none | A ledger network's id; with the next two it stands for a card (all three or none), over the folder's card for it |
| `node.relay.payment_ledger` | none | A node of it to read: a multiaddr with its PeerId |
| `node.relay.payment_genesis` | none | Its genesis hash (64 hex digits) |
| `node.relay.payment_networks` | `<profile dir>/networks` | The folder of network cards (`*.json`, one card each), put there by a package or an operator; two cards for one network that disagree on its genesis are both refused |
| `node.relay.payment_quote_hours` | 24 | How long a quote lasts, 1 to 168 |

Each has an environment variable (`PP_NODE_RELAY_PAYMENT_LEDGER`, …), as the relay's other settings. An operator reads
the offer and the payments from the shell with `pp-node operator offers` and `pp-node operator payments` (the
account's paid time, its quotes and what was counted); changing the offer stays the owner's app's, which holds the key.

## 4. What it shows

- `/metrics`: the price in force to friends, quotes by state (pending, credited, ended), the accounts read, and per
  network whether the relay can read it (docs/METRICS.md).
- `/status`: whether the relay can take payment and why not, with the owner's status page (home-node hn3), which
  reads the services the same way.
- `pp-node operator offers` / `payments`: the offers held, paid time, quotes and cursors; `payments reread` moves a
  cursor after a history in doubt (the node stopped; nothing is counted twice); `ledger-certificate` hands the reader
  a beacon certificate (the node stopped).
- Logs: each credit (account, reference, periods), each refusal of an offer, each stop of the watcher with its reason.

## 5. Tests

- `PaymentStore`, `RelayOffers`, `RelayPayments` on a fake clock with an in-memory ledger reader (an interface over the
  three reads: status, transfers to an account, account exists), covering every counting rule, the bounds, a short
  payment completed by a second transfer, a late payment within 7 days, a rewind, and a genesis other than the card's.
- The call path end to end in-process: an account asks a quote, the fake ledger gets the transfer, the watcher
  credits, `register` is taken; without it, `payment_required`.
- The node lab's N-RELAY-PAY: a real local ledger network (pp-ledger's smoke library), about an hour for finality.
- `CheckedLedger` on pp-ledger's in-process test chain (RP012): nodes that lie in each field, fall behind, stop
  advancing or go away for days; a cursor far under the final block reached while the chain moves and quotes read the
  same account; old or false account proofs; and its final block equal to `verify::finalUnderTip`'s.
- On pp-ledger lib-v7.5.0's test chain, which changes the beacon key and signs with any key it held: a key change in
  a block, with a node serving a proof without the certificate and the old key's higher tip; a takeover's
  certificate one node shows, bounding the later reads without it; and a statement the key signed naming a block the
  headers don't show final.
- On lib-v7.8.0: a rotation's certificate held out of band, bounding nothing alone and the old key from the first tip
  of its generation with it (the lowest tip kept, a higher one not); the same kept across a start, with and without the
  file; a takeover's certificate replacing a rotation's at one generation; a STATUS certificate the chain committed,
  skipped with no fault; a kept file too large to read; and a kept certificate no node takes yet, not written over by
  the lower one held until it is old.
- Open: equivocation (two signed tips at one height naming different blocks) and a final block a new tip's chain
  doesn't hold. The test chain signs only the block at a height, so equivocation needs a helper that signs a tip
  naming a given hash (asked of pp-ledger); both are read in the code only so far. And a kept certificate one node's
  authority can't take (an admin set changed along the chain) while another's can: it needs an admin set change on
  the test chain (asked of pp-ledger; a config update doesn't change the admin set).

## 6. What the relay says, and what an offer may promise

*Accepted with the store (RP009–RP011, Hongwei 2026-12-18); built with the store's step 6.* Three things the first
cut left out, so an owner's app builds an offer from what the relay really does, and a friend's app shows what it
really gets.

**The `offers` answer reports the relay** ([RP009](DECISIONS.md#rp009--the-offers-answer-reports-what-the-relay-takes-and-enforces)).
It is unsigned and open to anyone, before registering, so an invitee sees it too. Two keys are added beside `offers`
(a reader ignores keys it doesn't know):

```json
{ "schema_version": 1, "offers": [ … ],
  "payment_networks": [ "pp-devnet" ],
  "limits": { "grace_s": 2592000,
              "mailbox": { "retention_days": 7, "max_records": 1000, "max_bytes": 16777216 },
              "store":   { "quota_bytes": 268435456, "max_blob_bytes": 268435456, "max_hold_s": 0,
                           "max_pending": 4, "pending_s": 86400, "read_bytes_per_day": 4294967296,
                           "anyone_by": "nobody" } } }
```

- `payment_networks`: the ledger networks the relay can read (a card or the settings, RP003), the ones a priced offer
  may name. `[]` when none. The network's id only: the card's genesis and nodes stay the relay's.
- `limits.grace_s`: the relay's grace period (`node.relay.grace_days`), at the top so a relay with the store off reports
  it too: the grace after an account's standing ends and the shortest end notice ([store](../store/DESIGN.md) § 9).
  `store-list`'s `usage.grace_s` is the same number.
- `limits`: what the relay enforces now, from its settings (`node.mailbox.*`, `node.store.*`); `store` only while
  the store is on, with the values in force (a setting's 0 for "the quota" reported as the quota). The node-wide
  budgets, the disk reserve and the strangers' caps are the operator's and not reported (as in `store-list`).
- `limits.store` uses the key names and units of `store-list`'s `usage` ([store](../store/DESIGN.md)), so one reader
  serves both; `usage` keeps them beside the account's own use. An offer doesn't promise the store's limits: its
  signed bytes hold the mailbox's three only.

**`offer-set` checks what the offer promises** ([RP010](DECISIONS.md#rp010--offer-set-refuses-an-offer-that-promises-more-than-the-relay-enforces)).
The app copies `limits.mailbox` into the offer's `limits`; the relay refuses an offer that promises more than it
enforces: `retention_days`, `max_records` or `max_bytes` above its own. Promising less is allowed. Refused
`invalid_request` with `body.limits` (the relay's), so the app rebuilds the offer from them.

**`offer-set` checks the `pay_to` account** ([RP011](DECISIONS.md#rp011--offer-set-reads-the-pay_to-account-before-taking-a-price)).
A priced offer is taken only once the relay has read, on the ledger, that its `pay_to` account exists.

The order, the cheap checks first and the ledger last (today's steps 1–9 unchanged):

1.–9. as § 2 The offer (the owner's key; version and algorithm; the record and its signature; this relay and its
   owner; `who`; `issued_at`; payable; the same offer again; newer than the one held);
10. the limits: none above the relay's (`invalid_request`, `body.limits`);
11. a priced offer's network is one the relay can read (`payment_unavailable`, `body.reason` `no_network`);
12. a priced offer's `pay_to` exists on that ledger: an answer that it doesn't is refused (`payment_unavailable`,
    `body.reason` `no_account`); no answer from any ledger node is refused too (`payment_unavailable`,
    `body.reason` `ledger_unreachable`), and the owner's app tries again; it never takes a price unchecked;
13. taken: `{}`.

`body.reason` is added to every `payment_unavailable`, `pay-quote`'s too, with the watcher's reasons
(`no_network`, `ledger_unreachable`, `wrong_network`, `history_in_doubt`, `no_account`), so an app can say why.

