#include "node/relay/RelayOffers.h"

#include "common/Utilities.h"
#include "common/ValueJson.h"

#include <mutex>
#include <utility>
#include <vector>

namespace pp::node::relay {
using namespace ::pp::core;

struct RelayOffers::State {
  std::shared_ptr<PaymentStore> store;
  Options options;
  mutable std::mutex set_mu;

  int64_t Now() const { return options.clock ? options.clock() : util::NowUnixMs(); }

  /** `{schema_version: 1, offers: [...]}`: each held offer as received; `[]` when the relay is free. */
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
    RelayAnswer answer;
    answer.body.set("schema_version", int64_t{1});
    answer.body.set("offers", makeArray(std::move(offers)));
    return answer;
  }

  // The contract's order (NODE_RELAY_RECORDS.md § Giving a relay its offer): the owner's key held, then core's check
  // (ReceiveRelayOfferSet), against the offers held and the ledger networks the relay can read. One at a time, so two
  // offers sent together can't both pass the check against the same held one.
  RelayAnswer OfferSet(const Object& body) const {
    if (!options.owner) {
      return RelayRefusal("invalid_request", "this relay names no owner");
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
    const auto set =
        core::ReceiveRelayOfferSet(body, options.relay_id, *options.owner, *owner_key, held_offers, known, Now());
    switch (set.verdict) {
      case core::RelayOfferSetVerdict::kAlreadyHeld:
        return RelayAnswer{};
      case core::RelayOfferSetVerdict::kUpgradeRequired:
        return RelayRefusal("relay_upgrade_required", set.reason);
      case core::RelayOfferSetVerdict::kPaymentUnavailable:
        return RelayRefusal("payment_unavailable", set.reason);
      case core::RelayOfferSetVerdict::kRefused:
        return RelayRefusal("invalid_request", set.reason);
      case core::RelayOfferSetVerdict::kTaken:
        break;
    }
    if (auto put = store->PutOffer(
            {.who = static_cast<int>(set.offer.who), .issued_at_ms = set.offer.issued_at, .record = DumpJson(body)});
        !put) {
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
}

std::optional<core::RelayOffer> RelayOffers::InForce(const core::RelayOfferWho who) const {
  return state_->InForce(who);
}

} // namespace pp::node::relay
