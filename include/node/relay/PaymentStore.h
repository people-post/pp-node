#pragma once

#include "common/Error.h"
#include "node/relay/PaymentLedger.h"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "node/Names.h"

struct sqlite3;

namespace pp::node::relay {
using namespace ::pp::core;

/** An offer the relay holds (pp-specs NODE_RELAY_RECORDS.md § Offer): one per `who`, as the owner signed it. */
struct HeldOffer {
  /** 1 friends, 2 anyone (the offer's `who`). */
  int who = 1;
  int64_t issued_at_ms = 0;
  /** The offer's JSON as received, served as it is. */
  std::string record;
};

/** The provider's end notice the relay holds (NODE_RELAY_RECORDS.md § The end notice): one, as the owner signed it. */
struct HeldEndNotice {
  int64_t issued_at_ms = 0;
  /** The notice's JSON as received, served as it is. */
  std::string record;
};

/** How long a reference is kept after its quote ends (PAYMENT.md § What the relay counts: late is still paid). */
inline constexpr int64_t kReferenceKeepMs = 7LL * 24 * 60 * 60 * 1000;
/** What one period buys (PAYMENT.md: `periods` × 30 days). */
inline constexpr int64_t kPeriodMs = 30LL * 24 * 60 * 60 * 1000;

/** A quote the relay made (PAYMENT.md § The quote call): what it said, and what was counted for it. */
struct PaymentQuote {
  /** `pp-pay/1:…`: the transfer's whole `meta`. */
  std::string reference;
  std::string account_id;
  /** The ledger's `networkId` and the provider's account, from the offer it was made under. */
  std::string network;
  uint64_t pay_to = 0;
  uint64_t amount = 0;
  uint32_t periods = 0;
  /** The `issued_at` of the offer it was made under. */
  int64_t offer_issued_at_ms = 0;
  int64_t created_ms = 0;
  int64_t expires_at_ms = 0;
  /** The sum of its counted transfers. */
  uint64_t received = 0;
  /** When it was credited; none while pending. */
  std::optional<int64_t> credited_ms;
};

/** The kept quotes by state at a time: pending (not ended, not credited), credited, ended unpaid. */
struct PaymentQuoteCounts {
  int64_t pending = 0;
  int64_t credited = 0;
  int64_t ended = 0;
};

/** Where the watcher reads next for one (network, `pay_to`): the next block and the hash (raw) of the one before. */
struct PaymentCursor {
  uint64_t next_height = 0;
  std::string last_hash;
};

/** A (network, `pay_to`) with a reference still open. */
struct PaymentTarget {
  std::string network;
  uint64_t pay_to = 0;
  bool operator==(const PaymentTarget&) const = default;
};

/** What a reference has in blocks not yet final (PAYMENT.md § Admitted before it is final). */
struct PaymentSeen {
  /** The sum of its seen transfers. */
  uint64_t amount = 0;
  /** Unix seconds: the newest finality time among the blocks that hold them. */
  int64_t final_at_s = 0;
};

/** Admission lasts this long past the newest seen block's finality: the credit takes over before it ends. */
inline constexpr int64_t kAdmittedPastFinalMs = 60LL * 60 * 1000;

/**
 * Until when `quote` admits its account on `seen` (Unix ms), 0 when it doesn't: not credited, its received and seen
 * together reach its amount, and the hour past the newest seen block's finality is still ahead of `now_ms`.
 */
int64_t AdmittedUntil(const PaymentQuote& quote, const PaymentSeen& seen, int64_t now_ms);

/** A quote a page credited. */
struct PaymentCredit {
  std::string reference;
  std::string account_id;
  uint32_t periods = 0;
  int64_t paid_until_ms = 0;
};

/**
 * The relay's payment store (projects/relay-payment RP001): `<profile dir>/relay/payments.db` (0600, its folder 0700),
 * beside the registrations. The offers and the end notice the relay holds, the quotes, the transfers counted for them, the watcher's
 * cursors and each account's paid time. Its schema version is checked as the registrations' (a newer one is refused,
 * untouched). Thread-safe.
 *
 * A reference is open while its quote is pending and kept (until 7 days after it ends); it is dropped with its
 * counted transfers then (RP005), credited or not. A cursor lives while a reference to its account is open (RP006).
 */
class PaymentStore {
public:
  static constexpr int kSchemaVersion = 1; // free to change until a release carries it
  static constexpr const char* kFileName = "payments.db";
  static Roe<std::unique_ptr<PaymentStore>> Open(const std::string& dir);
  ~PaymentStore();
  PaymentStore(const PaymentStore&) = delete;
  PaymentStore& operator=(const PaymentStore&) = delete;

  /** Holds `offer` for its `who`, in place of the one held. */
  Roe<void> PutOffer(const HeldOffer& offer);
  /** The offer held for `who`, if any. */
  Roe<std::optional<HeldOffer>> Offer(int who);
  /** Every offer held, by `who`. */
  Roe<std::vector<HeldOffer>> Offers();

  /** Holds `notice` in place of the one held (a withdrawal, `ends_at` 0, is held too: a later one must be newer). */
  Roe<void> PutEndNotice(const HeldEndNotice& notice);
  /** The end notice held, if any. */
  Roe<std::optional<HeldEndNotice>> EndNotice();

  /** The account's paid time (Unix ms), 0 when it has none. */
  Roe<int64_t> PaidUntil(const std::string& account_id);
  /** Each account with paid time and its end (Unix ms), latest first. */
  Roe<std::vector<std::pair<std::string, int64_t>>> Paid();

  /**
   * Keeps a new quote and, if its (network, `pay_to`) has none, `start` as its cursor, in one transaction: the
   * reference is read for from no later than `start`.
   */
  Roe<void> PutQuote(const PaymentQuote& quote, const PaymentCursor& start);
  /** The quote for `reference`, if kept. */
  Roe<std::optional<PaymentQuote>> Quote(const std::string& reference);
  /** The account's kept quotes, newest first. */
  Roe<std::vector<PaymentQuote>> Quotes(const std::string& account_id);
  /** Every kept quote, newest first (the operator's view). */
  Roe<std::vector<PaymentQuote>> AllQuotes();
  /** How many quotes the relay keeps, all accounts together. */
  Roe<int64_t> QuoteCount();
  /** The kept quotes by state at `now_ms` (the metrics). */
  Roe<PaymentQuoteCounts> CountQuotes(int64_t now_ms);

  /** Each (network, `pay_to`) with a reference open at `now_ms`. */
  Roe<std::vector<PaymentTarget>> OpenTargets(int64_t now_ms);
  Roe<std::optional<PaymentCursor>> Cursor(const PaymentTarget& target);
  Roe<void> PutCursor(const PaymentTarget& target, const PaymentCursor& cursor);
  /** Every cursor, by network and `pay_to`. */
  Roe<std::vector<std::pair<PaymentTarget, PaymentCursor>>> Cursors();

  /**
   * Counts a page's transfers for `target` (PAYMENT.md § What the relay counts) and moves its cursor to `next`, in
   * one transaction. `transfers` are the page's native `T_DEFAULT` ones; each counts when its `meta` is a reference
   * open for `target` and its (height, index) was not counted on this network and genesis. A quote whose sum reaches
   * its amount is credited once: the account's paid time moves to max(now, paid time) + periods × 30 days.
   */
  Roe<std::vector<PaymentCredit>> Count(const PaymentTarget& target, const std::string& genesis_hash,
                                        const std::vector<LedgerTransfer>& transfers, const PaymentCursor& next,
                                        int64_t now_ms);

  /** Drops references past their keep time with their counted transfers, then cursors with no open reference. */
  Roe<void> Tidy(int64_t now_ms);

  /**
   * What the tail shows for `target` (its transfers past the final cursor, read through the tip), in place of what it
   * showed before: the native `T_DEFAULT` transfers whose `meta` is a reference open for `target`, summed per
   * reference with the newest finality time. By reference, so a resend in a later block moves it there. Kept in
   * memory only: after a restart the next read sees the tail again. Count takes what it counts off what is seen.
   */
  Roe<void> PutSeen(const PaymentTarget& target, const std::vector<LedgerTransfer>& tail);
  /** Forgets what was seen for `target`: its tail can't be read, so nobody is admitted early on it. */
  void ClearSeen(const PaymentTarget& target);
  /** What is seen for `reference`; none when nothing is. */
  std::optional<PaymentSeen> Seen(const std::string& reference) const;
  /** Until when the account is admitted on what is seen (Unix ms; AdmittedUntil over its kept quotes), 0 if not. */
  Roe<int64_t> AdmittedUntil(const std::string& account_id, int64_t now_ms);

  const std::string& Path() const { return path_; }

private:
  PaymentStore(sqlite3* db, std::string path);

  struct SeenEntry {
    PaymentTarget target;
    PaymentSeen seen;
  };

  mutable std::mutex mu_;
  sqlite3* db_ = nullptr;
  std::string path_;
  /** By reference: what its tail showed (PutSeen); in memory. */
  std::map<std::string, SeenEntry> seen_;
};

} // namespace pp::node::relay
