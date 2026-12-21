#include "node/relay/RelayOffers.h"

#include "common/Utilities.h"
#include "common/ValueJson.h"
#include "core/net/RelayPayment.h"

#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace pp::node::relay {
using namespace ::pp::core;

void RelayLimitsNow::SetMailbox(std::optional<core::RelayMailboxLimits> mailbox) {
  const std::lock_guard<std::mutex> lock(mu_);
  mailbox_ = std::move(mailbox);
}

void RelayLimitsNow::SetStore(std::optional<core::RelayStoreLimits> store) {
  const std::lock_guard<std::mutex> lock(mu_);
  store_ = std::move(store);
}

std::optional<core::RelayMailboxLimits> RelayLimitsNow::Mailbox() const {
  const std::lock_guard<std::mutex> lock(mu_);
  return mailbox_;
}

core::RelayLimits RelayLimitsNow::Limits() const {
  const std::lock_guard<std::mutex> lock(mu_);
  return core::RelayLimits{
      .grace_s = grace_s_, .mailbox = mailbox_.value_or(core::RelayMailboxLimits{}), .store = store_};
}

struct RelayOffers::State {
  std::shared_ptr<PaymentStore> store;
  Options options;
  mutable std::mutex set_mu;

  int64_t Now() const { return options.clock ? options.clock() : util::NowUnixMs(); }

  /**
   * `{schema_version: 1, offers: [...], payment_networks, limits, end?}`: each held offer as received (`[]` when the
   * relay is free), the ledger networks it can read, what it enforces, and the end notice in force as received.
   */
  RelayAnswer Offers() const {
    auto held = store->Offers();
    if (!held) {
      return RelayError(500, held.error().message);
    }
    std::vector<Value> offers;
    for (const HeldOffer& offer : *held) {
      if (auto json = TryParseObject(offer.record)) {
        offers.emplace_back(std::make_shared<Object>(std::move(*json)));
      }
    }
    std::vector<Value> networks;
    for (std::string& network : options.known_networks ? options.known_networks() : std::vector<std::string>{}) {
      networks.emplace_back(std::move(network));
    }
    RelayAnswer answer;
    answer.body.set("schema_version", int64_t{1});
    answer.body.set("offers", makeArray(std::move(offers)));
    answer.body.set("payment_networks", makeArray(std::move(networks)));
    answer.body.set("limits", core::RelayLimitsToJson(Limits()));
    if (auto end = HeldEnd(); end && end->notice.ends_at != 0) {
      if (auto json = TryParseObject(end->record)) {
        answer.body.set("end", std::make_shared<Object>(std::move(*json)));
      }
    }
    return answer;
  }

  core::RelayLimits Limits() const { return options.limits ? options.limits->Limits() : core::RelayLimits{}; }

  struct Held {
    core::RelayEndNotice notice;
    std::string record;
  };
  std::optional<Held> HeldEnd() const {
    const auto held = store->EndNotice();
    if (!held || !*held) {
      return std::nullopt;
    }
    const auto json = TryParseObject((*held)->record);
    if (!json) {
      return std::nullopt;
    }
    auto notice = core::RelayEndNoticeFromJson(*json);
    if (!notice) {
      return std::nullopt;
    }
    return Held{.notice = std::move(notice.value()), .record = (*held)->record};
  }

  // The contract's order (NODE_RELAY_RECORDS.md § Giving a relay its offer): the owner's key held, then core's check
  // (ReceiveRelayOfferSet), against the offers held and the ledger networks the relay can read. One at a time, so two
  // offers sent together can't both pass the check against the same held one.
  /**
   * OWNER_STATUS.md § Refusals: `owner_only` when the relay names no owner, or the record names another provider (a
   * record naming none is malformed: core's check refuses it `invalid_request`).
   */
  std::optional<RelayAnswer> NotTheOwner(const Object& body) const {
    if (!options.owner) {
      return RelayRefusal("owner_only", "this relay names no owner");
    }
    const std::string provider = body.getString("provider").value_or("");
    if (!provider.empty() && provider != *options.owner) {
      return RelayRefusal("owner_only", "only this relay's owner sets it");
    }
    return std::nullopt;
  }

  RelayAnswer OfferSet(const Object& body) const {
    if (auto refused = NotTheOwner(body)) {
      return std::move(*refused);
    }
    const auto owner_key = options.owner_key ? options.owner_key() : std::nullopt;
    if (!owner_key) {
      return RelayRefusal("invalid_request",
                          "this node holds no key of its owner: claim it, or register the owner here");
    }
    const std::lock_guard<std::mutex> lock(set_mu);
    auto held = store->Offers();
    if (!held) {
      return RelayError(500, held.error().message);
    }
    std::vector<core::RelayOffer> held_offers;
    for (const HeldOffer& h : *held) {
      if (auto offer = ReadHeld(h)) {
        held_offers.push_back(std::move(*offer));
      }
    }
    const std::vector<std::string> known =
        options.known_networks ? options.known_networks() : std::vector<std::string>{};
    const auto enforced = options.limits ? options.limits->Mailbox() : std::nullopt;
    const auto set = core::ReceiveRelayOfferSet(body, options.relay_id, *options.owner, *owner_key, held_offers, known,
                                                Now(), enforced);
    switch (set.verdict) {
      case core::RelayOfferSetVerdict::kAlreadyHeld:
        return RelayAnswer{};
      case core::RelayOfferSetVerdict::kUpgradeRequired:
        return RelayRefusal("relay_upgrade_required", set.reason);
      case core::RelayOfferSetVerdict::kPaymentUnavailable:
        return RelayPaymentUnavailable(core::RelayPaymentUnavailableReasonName(set.payment_reason), set.reason);
      case core::RelayOfferSetVerdict::kRefused: {
        RelayAnswer refused = RelayRefusal("invalid_request", set.reason);
        if (set.above_limits) {
          refused.body.set("limits", core::RelayLimitsToJson(Limits()));
        }
        return refused;
      }
      case core::RelayOfferSetVerdict::kTaken:
        break;
    }
    // Last, and alone on the ledger (RP011): a price is taken only once its `pay_to` account is read to exist.
    if (set.offer.price_minor > 0) {
      const auto pay_to = core::RelayOfferPayment(set.offer);
      if (!pay_to) {
        return RelayRefusal("invalid_request", pay_to.error().message);
      }
      const PaymentWatcher::Availability read =
          options.check_pay_to
              ? options.check_pay_to(PaymentTarget{.network = pay_to->network_id, .pay_to = pay_to->account})
              : PaymentWatcher::Availability{.available = false,
                                             .reason = "this relay reads no ledger",
                                             .code = RelayPaymentUnavailableReason::kNoNetwork};
      if (!read.available) {
        return RelayPaymentUnavailable(core::RelayPaymentUnavailableReasonName(read.code), read.reason);
      }
    }
    if (auto put = store->PutOffer(
            {.who = static_cast<int>(set.offer.who), .issued_at_ms = set.offer.issued_at, .record = DumpJson(body)});
        !put) {
      return RelayError(500, put.error().message);
    }
    return RelayAnswer{};
  }

  // `end-set` (NODE_RELAY_RECORDS.md § The end notice): the owner's key held, then core's check against the notice held
  // and the grace. One at a time, as offers.
  RelayAnswer EndSet(const Object& body) const {
    if (auto refused = NotTheOwner(body)) {
      return std::move(*refused);
    }
    const auto owner_key = options.owner_key ? options.owner_key() : std::nullopt;
    if (!owner_key) {
      return RelayRefusal("invalid_request",
                          "this node holds no key of its owner: claim it, or register the owner here");
    }
    const std::lock_guard<std::mutex> lock(set_mu);
    const auto held = HeldEnd();
    const auto set = core::ReceiveRelayEndSet(body, options.relay_id, *options.owner, *owner_key,
                                              held ? std::optional<core::RelayEndNotice>(held->notice) : std::nullopt,
                                              options.limits ? options.limits->GraceS() : 0, Now());
    switch (set.verdict) {
      case core::RelayEndSetVerdict::kAlreadyHeld:
        return RelayAnswer{};
      case core::RelayEndSetVerdict::kUpgradeRequired:
        return RelayRefusal("relay_upgrade_required", set.reason);
      case core::RelayEndSetVerdict::kRefused:
        return RelayRefusal("invalid_request", set.reason);
      case core::RelayEndSetVerdict::kTaken:
        break;
    }
    if (auto put = store->PutEndNotice({.issued_at_ms = set.notice.issued_at, .record = DumpJson(body)}); !put) {
      return RelayError(500, put.error().message);
    }
    return RelayAnswer{};
  }

  static std::optional<core::RelayOffer> ReadHeld(const HeldOffer& held) {
    const auto json = TryParseObject(held.record);
    if (!json) {
      return std::nullopt;
    }
    auto offer = core::RelayOfferFromJson(*json);
    if (!offer) {
      return std::nullopt;
    }
    return std::move(offer.value());
  }

  std::optional<core::RelayOffer> InForce(const core::RelayOfferWho who) const {
    const auto held = store->Offer(static_cast<int>(who));
    if (!held || !*held) {
      return std::nullopt;
    }
    return ReadHeld(**held);
  }
};
RelayOffers::RelayOffers(std::shared_ptr<PaymentStore> store, Options options) : state_(std::make_shared<State>()) {
  state_->store = std::move(store);
  state_->options = std::move(options);
}

void RelayOffers::AddCalls(RelayCallRouter& router) const {
  router.Add("offers", [state = state_](const std::string&, const Object&) { return state->Offers(); });
  router.Add("offer-set", [state = state_](const std::string&, const Object& body) { return state->OfferSet(body); });
  router.Add("end-set", [state = state_](const std::string&, const Object& body) { return state->EndSet(body); });
}

std::optional<core::RelayEndNotice> RelayOffers::EndNotice() const {
  auto held = state_->HeldEnd();
  if (!held || held->notice.ends_at == 0) {
    return std::nullopt;
  }
  return std::move(held->notice);
}

std::optional<core::RelayOffer> RelayOffers::InForce(const core::RelayOfferWho who) const {
  return state_->InForce(who);
}

} // namespace pp::node::relay
