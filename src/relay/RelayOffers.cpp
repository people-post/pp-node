#include "node/relay/RelayOffers.h"

#include "common/Utilities.h"
#include "common/ValueJson.h"

#include <utility>
#include <vector>

namespace pp::node::relay {
using namespace ::pp::core;

struct RelayOffers::State {
  std::shared_ptr<PaymentStore> store;
  Options options;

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

  RelayAnswer OfferSet(const Object& body) const {
    if (options.relay_id.empty() || !options.owner) {
      return RelayRefusal("invalid_request", "this relay names no owner");
    }
    const auto owner_key = options.owner_key ? options.owner_key() : std::nullopt;
    if (!owner_key) {
      return RelayRefusal("invalid_request",
                          "this node holds no key of its owner: claim it, or register the owner here");
    }
    core::RelayOffer offer;
    const auto read = core::ReadSignedRelayOffer(body, *owner_key, &offer);
    if (read.needs_update()) {
      return RelayRefusal("relay_upgrade_required", read.detail);
    }
    if (!read.accepted()) {
      return RelayRefusal("invalid_request", read.detail);
    }
    if (offer.provider != *options.owner) {
      return RelayRefusal("invalid_request", "the offer's provider is not this relay's owner");
    }
    if (offer.relay_id.ToString() != options.relay_id) {
      return RelayRefusal("invalid_request", "the offer is for another relay");
    }
    if (offer.who != core::RelayOfferWho::Friends) {
      return RelayRefusal("invalid_request", "offers to anyone are not taken yet");
    }
    if (offer.issued_at > Now() + kOfferClockSkewMs) {
      return RelayRefusal("invalid_request", "the offer's issued_at is ahead of this relay's clock");
    }
    if (offer.price_minor != 0) {
      return RelayRefusal("invalid_request", "this relay takes no priced offer yet");
    }
    const int who = static_cast<int>(offer.who);
    auto held = store->Offer(who);
    if (!held) {
      return RelayError(500, held.error().message);
    }
    if (*held) {
      // The held one again (the same signed fields: a signature is randomised, so a resend may carry another) is taken;
      // an older one, or another at the same time, would put an earlier offer back.
      if (const auto held_json = TryParseObject((*held)->record)) {
        if (const auto held_offer = core::RelayOfferFromJson(*held_json);
            held_offer && core::RelayOfferSignedBytes(*held_offer) == core::RelayOfferSignedBytes(offer)) {
          return RelayAnswer{};
        }
      }
      if (offer.issued_at <= (*held)->issued_at_ms) {
        return RelayRefusal("invalid_request", "the relay holds an offer issued at the same time or later");
      }
    }
    if (auto put = store->PutOffer({.who = who, .issued_at_ms = offer.issued_at, .record = DumpJson(body)}); !put) {
      return RelayError(500, put.error().message);
    }
    return RelayAnswer{};
  }

  std::optional<core::RelayOffer> InForce(const core::RelayOfferWho who) const {
    const auto held = store->Offer(static_cast<int>(who));
    if (!held || !*held) {
      return std::nullopt;
    }
    const auto json = TryParseObject((*held)->record);
    if (!json) {
      return std::nullopt;
    }
    auto offer = core::RelayOfferFromJson(*json);
    if (!offer) {
      return std::nullopt;
    }
    return std::move(offer.value());
  }
};

RelayOffers::RelayOffers(std::shared_ptr<PaymentStore> store, Options options)
    : state_(std::make_shared<State>(State{std::move(store), std::move(options)})) {}

void RelayOffers::AddCalls(RelayCallRouter& router) const {
  router.Add("offers", [state = state_](const std::string&, const Object&) { return state->Offers(); });
  router.Add("offer-set", [state = state_](const std::string&, const Object& body) { return state->OfferSet(body); });
}

std::optional<core::RelayOffer> RelayOffers::InForce(const core::RelayOfferWho who) const {
  return state_->InForce(who);
}

} // namespace pp::node::relay
