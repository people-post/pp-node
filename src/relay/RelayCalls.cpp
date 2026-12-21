#include "node/relay/RelayCalls.h"

#include "amp/link/RequestServer.h"
#include "common/ValueJson.h"
#include "common/metrics/MetricsRegistry.h"

#include <string_view>
#include <utility>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

/** PROTOCOL.md § Refusals: each code's status. */
int StatusOf(const std::string_view code) {
  struct Row {
    std::string_view code;
    int status;
  };
  static constexpr Row kTable[] = {
      {"wrong_audience", 401},
      {"client_upgrade_required", 426},
      {"relay_upgrade_required", 400},
      {"invalid_account_card", 400},
      {"account_card_mismatch", 400},
      {"account_card_too_large", 400},
      {"invalid_card_relays", 400},
      {"not_registered", 403},
      {"registration_expired", 404},
      {"invite_required", 403},
      {"recipient_not_registered", 404},
      {"sender_key_required", 401},
      {"grant_expired", 401},
      {"invalid_grant", 401},
      {"payment_required", 402},
      {"stranger_quota_exceeded", 429},
      {"rate_limited", 429},
      {"registration_mismatch", 409},
      {"binding_mismatch", 409},
      {"relay_identity_unavailable", 503},
      // PROVIDER_RECEIPT.md § Refusals.
      {"receipt_required", 403},
      {"receipt_expired", 401},
      {"invalid_receipt", 401},
      {"receipt_revoked", 403},
      {"owner_only", 403},
      {"invalid_revoke", 400},
      // The registrar cannot sign for its provider now (Hongwei, 2026-12-01): temporary, as relay_identity_unavailable.
      {"registrar_unavailable", 503},
      {"busy", 503},
      // PAYMENT.md § Refusals: the relay has a price but cannot take payment now.
      {"payment_unavailable", 503},
      // CLAIM.md § Refusals.
      {"already_claimed", 409},
      {"invalid_claim_secret", 403},
      {"invalid_claim_certificate", 400},
  };
  for (const Row& row : kTable) {
    if (row.code == code) {
      return row.status;
    }
  }
  return 400;
}

/** Counts one answered call by its op (one this relay serves, else "unknown") and whether it was accepted. */
void CountCall(const std::string& op, const RelayAnswer& answer) {
  MetricsRegistry::Global()
      .Counter("pp_relay_calls_total", "Relay protocol calls answered, by call and outcome",
               {{"op", op}, {"outcome", answer.status >= 200 && answer.status < 300 ? "ok" : "refused"}})
      .Inc();
}

} // namespace

RelayAnswer RelayRefusal(const std::string& code, const std::string& detail) {
  RelayAnswer answer;
  answer.status = StatusOf(code);
  answer.code = code;
  answer.body.set("error", detail.empty() ? code : detail);
  return answer;
}

RelayAnswer RelayPaymentUnavailable(const std::string_view reason, const std::string& detail) {
  RelayAnswer answer = RelayRefusal("payment_unavailable", detail);
  if (!reason.empty()) {
    answer.body.set("reason", std::string(reason));
  }
  return answer;
}

RelayAnswer RelayError(const int status, const std::string& detail) {
  RelayAnswer answer;
  answer.status = status;
  answer.body.set("error", detail);
  return answer;
}

std::vector<uint8_t> EncodeRelayAnswer(const RelayAnswer& answer) {
  Object frame;
  frame.set("status", int64_t{answer.status});
  if (!answer.code.empty()) {
    frame.set("code", answer.code);
  }
  frame.set("body", answer.body);
  const std::string text = DumpJson(frame);
  return {text.begin(), text.end()};
}

void RelayCallRouter::Add(const std::string& op, RelayCallHandler handler) {
  handlers_[op] = std::move(handler);
}

void RelayCallRouter::AddLinked(const std::string& op, RelayLinkedHandler handler) {
  linked_[op] = std::move(handler);
}

void RelayCallRouter::AddHeld(const std::string& op, RelayHeldHandler handler) {
  held_[op] = std::move(handler);
}

void RelayCallRouter::Remove(const std::string& op) {
  handlers_.erase(op);
  linked_.erase(op);
  held_.erase(op);
}

void RelayCallRouter::Serve(const std::string& peer_id, const std::vector<uint8_t>& frame,
                            const std::shared_ptr<pp::amp::ServedReply>& reply, const pp::amp::LinkHandle link) const {
  if (!held_.empty()) {
    const auto request = TryParseObject(std::string(frame.begin(), frame.end()));
    const std::string op = request ? request->getString("op").value_or("") : std::string();
    if (const auto it = held_.find(op); it != held_.end()) {
      if (auto refused = gate_ ? gate_(op) : std::nullopt) {
        CountCall(op, *refused);
        (void)reply->Reply(EncodeRelayAnswer(*refused));
        return;
      }
      static const Object kNoBody;
      const Object* body = request->getObject("body");
      const auto answer = it->second(peer_id, body ? *body : kNoBody, reply);
      CountCall(op, answer ? *answer : RelayAnswer{});
      if (answer) {
        (void)reply->Reply(EncodeRelayAnswer(*answer));
      }
      return;
    }
  }
  (void)reply->Reply(EncodeRelayAnswer(Route(peer_id, frame, link)));
}

RelayAnswer RelayCallRouter::Route(const std::string& peer_id, const std::vector<uint8_t>& frame,
                                   const pp::amp::LinkHandle link) const {
  const auto request = TryParseObject(std::string(frame.begin(), frame.end()));
  if (!request) {
    RelayAnswer answer = RelayRefusal("relay_upgrade_required", "the request is not a JSON object");
    CountCall("unknown", answer);
    return answer;
  }
  const auto op = request->getString("op");
  if (!op || op->empty()) {
    RelayAnswer answer = RelayRefusal("relay_upgrade_required", "the request names no op");
    CountCall("unknown", answer);
    return answer;
  }
  const auto it = handlers_.find(*op);
  const auto linked = linked_.find(*op);
  if (it == handlers_.end() && linked == linked_.end()) {
    RelayAnswer answer = RelayRefusal("relay_upgrade_required", "this relay does not serve " + *op);
    CountCall("unknown", answer);
    return answer;
  }
  if (auto refused = gate_ ? gate_(*op) : std::nullopt) {
    CountCall(*op, *refused);
    return std::move(*refused);
  }
  static const Object kNoBody;
  const Object* body = request->getObject("body");
  RelayAnswer answer = it != handlers_.end() ? it->second(peer_id, body ? *body : kNoBody)
                                             : linked->second(RelayCaller{peer_id, link}, body ? *body : kNoBody);
  CountCall(*op, answer);
  return answer;
}

} // namespace pp::node::relay
