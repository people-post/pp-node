#include "node/relay/RelayPayments.h"

#include "node/relay/RelaySignedCall.h"

#include "common/Utilities.h"
#include "core/net/RelayPayment.h"

#include <sodium.h>

#include <mutex>
#include <utility>

namespace pp::node::relay {
using namespace ::pp::core;

struct RelayPayments::State {
  std::shared_ptr<PaymentStore> store;
  std::shared_ptr<PaymentWatcher> watcher;
  Options options;
  // One quote made at a time: the bounds and "the same quote again" are checked against what is kept.
  std::mutex make_mu;

  int64_t Now() const { return options.clock ? options.clock() : util::NowUnixMs(); }

  core::PayReferenceBytes Random() const {
    if (options.random) {
      return options.random();
    }
    core::PayReferenceBytes bytes{};
    randombytes_buf(bytes.data(), bytes.size());
    return bytes;
  }

  static RelayAnswer Answer(const core::RelayPayQuote& quote) {
    RelayAnswer answer;
    answer.body = core::RelayPayQuoteToJson(quote);
    return answer;
  }

  static RelayAnswer Answer(const PaymentQuote& q, const int64_t paid_until, const int64_t now) {
    core::RelayPayQuote quote;
    quote.state = q.credited_ms           ? core::RelayPayState::kCredited
                  : now > q.expires_at_ms ? core::RelayPayState::kExpired
                                          : core::RelayPayState::kPending;
    quote.paid_until = paid_until;
    quote.network = q.network;
    quote.pay_to = q.pay_to;
    quote.amount = q.amount;
    quote.received = q.received;
    quote.periods = q.periods;
    quote.reference = q.reference;
    quote.expires_at = q.expires_at_ms;
    return Answer(quote);
  }

  RelayAnswer PayQuote(const Object& body) {
    const int64_t now = Now();
    const auto check = CheckSignedCall(*RelaySignedCallSpec("pay-quote"), body, options.audience, now, {});
    if (!check.ok()) {
      return check.refusal;
    }
    const std::string& account = check.call->account_id;
    const uint64_t periods = body.getNonNegInt("periods").value_or(0); // present: the signed bytes need it
    if (periods > core::kMaxRelayPayPeriods) {
      return RelayRefusal("invalid_request", "periods is 0 (the status) or 1 to 12");
    }
    if (options.check_payer) {
      if (auto refused = options.check_payer(account, body)) {
        return std::move(*refused);
      }
    }
    auto paid_until = store->PaidUntil(account);
    if (!paid_until) {
      return RelayError(500, paid_until.error().message);
    }
    const auto offer = options.offer ? options.offer() : std::nullopt;
    if (!offer || !core::RelayOfferIsPriced(*offer) || account == options.owner) {
      return Answer(core::RelayPayQuote{.state = core::RelayPayState::kFree, .paid_until = *paid_until});
    }

    const std::lock_guard<std::mutex> lock(make_mu);
    auto kept = store->Quotes(account);
    if (!kept) {
      return RelayError(500, kept.error().message);
    }
    if (periods == 0) {
      if (kept->empty()) {
        return Answer(core::RelayPayQuote{.state = core::RelayPayState::kNone, .paid_until = *paid_until});
      }
      return Answer(kept->front(), *paid_until, now);
    }
    // The same quote again: pending, not ended, for these periods, under the offer now in force.
    for (const PaymentQuote& q : *kept) {
      if (q.periods == periods && !q.credited_ms && now <= q.expires_at_ms &&
          q.offer_issued_at_ms == offer->issued_at) {
        return Answer(q, *paid_until, now);
      }
    }
    if (kept->size() >= kMaxQuotesPerAccount) {
      return RelayRefusal("busy", "this account has as many quotes as a relay keeps; try when one has ended");
    }
    auto count = store->QuoteCount();
    if (!count) {
      return RelayError(500, count.error().message);
    }
    if (*count >= kMaxKeptQuotes) {
      return RelayRefusal("busy", "this relay keeps as many quotes as it can; try later");
    }
    auto pay_to = core::RelayOfferPayment(*offer);
    if (!pay_to) {
      return RelayRefusal("payment_unavailable", pay_to.error().message);
    }
    const PaymentTarget target{.network = pay_to->network_id, .pay_to = pay_to->account};
    auto start = watcher ? watcher->StartCursor(target) : Roe<PaymentCursor>(Error("this relay reads no ledger"));
    if (!start) {
      return RelayRefusal("payment_unavailable", start.error().message);
    }
    const PaymentQuote quote{.reference = core::PayReferenceText(Random()),
                             .account_id = account,
                             .network = target.network,
                             .pay_to = target.pay_to,
                             .amount = periods * offer->price_minor, // the price is at most (2^64 - 1) / 12
                             .periods = static_cast<uint32_t>(periods),
                             .offer_issued_at_ms = offer->issued_at,
                             .created_ms = now,
                             .expires_at_ms = now + options.quote_ms};
    if (auto put = store->PutQuote(quote, *start); !put) {
      return RelayError(500, put.error().message);
    }
    return Answer(quote, *paid_until, now);
  }
};

RelayPayments::RelayPayments(std::shared_ptr<PaymentStore> store, std::shared_ptr<PaymentWatcher> watcher,
                             Options options)
    : state_(std::make_shared<State>()) {
  state_->store = std::move(store);
  state_->watcher = std::move(watcher);
  state_->options = std::move(options);
}

std::function<std::optional<int64_t>(const std::string&)> RelayPayments::PaidTime() const {
  return [state = state_](const std::string& account_id) -> std::optional<int64_t> {
    const auto offer = state->options.offer ? state->options.offer() : std::nullopt;
    if (!offer || !core::RelayOfferIsPriced(*offer)) {
      return std::nullopt;
    }
    auto paid = state->store->PaidUntil(account_id);
    return paid ? *paid : int64_t{0};
  };
}

void RelayPayments::AddCalls(RelayCallRouter& router) const {
  router.Add("pay-quote", [state = state_](const std::string&, const Object& body) { return state->PayQuote(body); });
}

} // namespace pp::node::relay
