# Paying a relay — design

**Status:** Proposed (RP001–RP007, [DECISIONS.md](DECISIONS.md)); building ([CURRENT_STATE.md](CURRENT_STATE.md)),
order in [PHASES.md](PHASES.md).  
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
- **`relay-pay-quote`** gives an account a quote (where to pay, how much, a reference, until when) or its status.
- **The watcher** reads the ledger's final transfers to the offer's `pay_to` and credits each quote paid in full.
- **Paid time** is one more condition on `register` and on the receipt's renewal (`payment_required` without it); a
  receipt never ends past it. The owner pays nothing.
- **`payment_unavailable`** answers the quote while the relay can't take payment: no ledger node to read, another
  network or genesis than pinned, a history in doubt, or a `pay_to` account that doesn't exist.

## 2. The parts

Each part holds one state and is tested alone ([RP001](DECISIONS.md#rp001--four-parts-one-store-of-their-own)).

| Part | Holds | Calls |
|------|-------|-------|
| `PaymentStore` | `<profile dir>/relay/payments.db`: the offers, the quotes, the counted transfers, the paid time, the watcher's cursors and pinned genesis | — |
| `RelayOffers` | The offer in force, per `who` | `offers`, `offer-set` |
| `PaymentWatcher` | Whether the relay can take payment now, and why not | — (its thread reads the ledger) |
| `RelayPayments` | Nothing of its own: quotes and paid time are the store's | `relay-pay-quote`; the paid-time check `RelayRegistrations` asks |

`RelayService` builds them on a relay with a certificate naming its owner, beside `RelayRegistrations`, and stops the
watcher before the mesh.

### The offer

- `offer-set` takes the offer as NODE_RELAY_RECORDS § Giving a relay its offer says: this relay's id, its owner as the
  provider, `issued_at` at most 5 minutes ahead and later than the held one's for the same `who`. The provider's key
  is the owner's **registered** key, as for invites ([RP002](DECISIONS.md#rp002--the-offer-is-checked-against-the-owners-registered-key)):
  an owner not registered here can't set an offer yet (`invalid_request`, saying so).
- A priced offer needs its `pay_to` entry and `period` `month`; one without is refused. Before taking a priced
  offer the relay checks, through the watcher's ledger node, that the network is the one it reads and that `pay_to`
  exists: an offer it couldn't be paid under isn't taken.
- The offer's JSON is kept as received and served as it is.

### The quote

- References are 16 bytes from the system's secure random source, written as the contract says (`pp-pay/1:` + 22
  base64url characters).
- A quote lasts 24 hours by default (`relay.payment_quote_hours`, 1 to 168). Bounds: 4 kept references per account
  (the contract's), 10,000 relay-wide (`busy` past either).
- A quote records what it said (`network`, `pay_to`, `amount`, `periods`) and the `issued_at` of the offer it was made
  under, so "made under the offer now in force" is a comparison, and a quote keeps its terms after a new offer.
- A reference is kept until 7 days after `expires_at`, or until it is credited and its keep time has passed, then
  dropped with its counted transfers' rows ([RP005](DECISIONS.md#rp005--counted-transfers-are-kept-as-long-as-their-reference)).

### The watcher

- One thread. It reads only while a kept reference is open (pending and not dropped), every 20 seconds, and once at
  start; idle, it reads nothing.
- **Ledger node:** the one named by `relay.payment_ledger` (a multiaddr ending in `/p2p/<PeerId>`), reached with
  pp-ledger's client over this node's own Amp, as the ledger role is ([RP003](DECISIONS.md#rp003--the-ledger-node-is-the-operators-setting-reached-over-the-nodes-amp)).
  None set: the relay can't take payment.
- **The pin:** per `networkId`, the genesis hash `relay.payment_genesis` names, or, without it, the first the ledger
  node serves, kept in the store ([RP004](DECISIONS.md#rp004--the-genesis-is-pinned-by-setting-or-on-first-read)). A
  page with another network or genesis stops the watcher until a person looks.
- **The cursor** is per (network, `pay_to`): the first read starts at the ledger's `finalizedHeight + 1` (an empty
  page whose `nextHeight` and `lastHash` are the cursor) when a quote opens the first reference to that account, and
  the cursor is dropped when none is open ([RP006](DECISIONS.md#rp006--the-watcher-reads-from-the-first-open-reference-on-and-forgets-when-none-is-open)).
  Each page is checked for `rewound`; a rewind stops crediting (a history in doubt) and is logged for a
  person.
- **Counting** is the contract's § What the relay counts: `T_DEFAULT` (type 0), token 0, `meta` equal to a kept
  reference byte for byte, `(height, index)` not counted before on this network and genesis; `amount` adds up, `fee`
  is the payer's. The quote is credited once when the sum reaches its `amount`: paid time moves to
  `max(now, paid_until) + periods × 30 days`, in the same store transaction as the counted rows and the cursor.
- **Unavailable** when: no ledger node set; it doesn't answer (after 3 failed reads in a row); another network or
  genesis; a rewind; the offer's `pay_to` missing on the ledger (checked when an offer is taken and every 10 minutes
  while one is priced). Each has a reason the status page and the log show.

### Paid time and admission

- `RelayRegistrations` takes a paid-time check (a function `RelayPayments` gives; none on a free relay). On a priced
  relay, `register` and `receipt` from any account but the owner need `paid_until` after now, else `payment_required`
  (402). A registration's end, and a receipt's, is at most `paid_until`.
- A relay that becomes priced keeps today's registrations until their next receipt renewal, as the contract says
  (§ Pricing a relay that already has friends): nothing is ended at `offer-set`.
- `periods` 0 (the status) answers `free` on a free relay and for the owner; `none` with no kept quote; else the newest
  kept quote's state.

## 3. Settings and operators

| Setting | Default | What |
|---------|---------|------|
| `relay.payment_ledger` | none | The ledger node the watcher reads: a multiaddr with its PeerId |
| `relay.payment_genesis` | none | The genesis hash pinned for the offer's network (hex); none: the first one read |
| `relay.payment_quote_hours` | 24 | How long a quote lasts, 1 to 168 |

Each has an environment variable (`PP_NODE_RELAY_PAYMENT_LEDGER`, …), as the relay's other settings. An operator reads
the offer and the payments from the shell with `pp-node operator offers` and `pp-node operator payments` (the
account's paid time, its quotes and what was counted); changing the offer stays the owner's app's, which holds the key.

## 4. What it shows

- `/status` and `/metrics`: whether the relay is priced, whether it can take payment (and why not), open references,
  quotes made and credited, the watcher's last read. The owner's status page (home-node hn3) shows the same.
- Logs: each credit (account, reference, periods), each refusal of an offer, each stop of the watcher with its reason.

## 5. Tests

- `PaymentStore`, `RelayOffers`, `RelayPayments` on a fake clock with an in-memory ledger reader (an interface over the
  three reads: status, transfers to an account, account exists), covering every counting rule, the bounds, a short
  payment completed by a second transfer, a late payment within 7 days, a rewind, and a change of genesis.
- The call path end to end in-process: an account asks a quote, the fake ledger gets the transfer, the watcher
  credits, `register` is taken; without it, `payment_required`.
- The node lab (N-RELAY-PAY) with a real ledger once the devnet's lib-v4 genesis is up.
