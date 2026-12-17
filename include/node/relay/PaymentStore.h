#pragma once

#include "common/Error.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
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

/**
 * The relay's payment store (projects/relay-payment RP001): `<profile dir>/relay/payments.db` (0600, its folder 0700),
 * beside the registrations. The offers the relay holds and each account's paid time; the quotes, the transfers
 * counted for them and the watcher's cursors join them with the watcher (PHASES step 2). Its schema version is checked
 * as the registrations' (a newer one is refused, untouched). Thread-safe.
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

  /** The account's paid time (Unix ms), 0 when it has none. */
  Roe<int64_t> PaidUntil(const std::string& account_id);

  const std::string& Path() const { return path_; }

private:
  PaymentStore(sqlite3* db, std::string path);

  mutable std::mutex mu_;
  sqlite3* db_ = nullptr;
  std::string path_;
};

} // namespace pp::node::relay
