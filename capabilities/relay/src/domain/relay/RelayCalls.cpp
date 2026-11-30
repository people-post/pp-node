#include "domain/relay/RelayCalls.h"

#include "common/ValueJson.h"

#include <string_view>
#include <utility>

namespace pbr::relay {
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
      {"busy", 503},
  };
  for (const Row& row : kTable) {
    if (row.code == code) {
      return row.status;
    }
  }
  return 400;
}

} // namespace

RelayAnswer RelayRefusal(const std::string& code, const std::string& detail) {
  RelayAnswer answer;
  answer.status = StatusOf(code);
  answer.code = code;
  answer.body.set("error", detail.empty() ? code : detail);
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

void RelayCallRouter::AddHeld(const std::string& op, RelayHeldHandler handler) {
  held_[op] = std::move(handler);
}

void RelayCallRouter::Remove(const std::string& op) {
  handlers_.erase(op);
  held_.erase(op);
}

std::optional<RelayAnswer> RelayCallRouter::RouteMaybeHeld(
    const std::string& peer_id, const std::vector<uint8_t>& frame,
    const std::function<std::shared_ptr<RelayStream>()>& open_stream) const {
  if (!held_.empty()) {
    const auto request = TryParseObject(std::string(frame.begin(), frame.end()));
    const std::string op = request ? request->getString("op").value_or("") : std::string();
    if (const auto it = held_.find(op); it != held_.end()) {
      static const Object kNoBody;
      const Object* body = request->getObject("body");
      return it->second(peer_id, body ? *body : kNoBody, open_stream());
    }
  }
  return Route(peer_id, frame);
}

RelayAnswer RelayCallRouter::Route(const std::string& peer_id, const std::vector<uint8_t>& frame) const {
  const auto request = TryParseObject(std::string(frame.begin(), frame.end()));
  if (!request) {
    return RelayRefusal("relay_upgrade_required", "the request is not a JSON object");
  }
  const auto op = request->getString("op");
  if (!op || op->empty()) {
    return RelayRefusal("relay_upgrade_required", "the request names no op");
  }
  const auto it = handlers_.find(*op);
  if (it == handlers_.end()) {
    return RelayRefusal("relay_upgrade_required", "this relay does not serve " + *op);
  }
  static const Object kNoBody;
  const Object* body = request->getObject("body");
  return it->second(peer_id, body ? *body : kNoBody);
}

} // namespace pbr::relay
