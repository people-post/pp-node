#include "StoreGate.h"

#include <utility>

namespace pp::node::store {
using namespace ::pp::core;

relay::CallerKey StoreGate::Keys() const {
  return [registered = deps_.registrations.Keys(), db = deps_.db](
             const std::string& account_id, const Object& body) -> std::variant<std::string, relay::RelayAnswer> {
    auto key = registered(account_id, body);
    if (std::holds_alternative<std::string>(key)) {
      return key;
    }
    if (auto kept = db->KeyOf(account_id); kept && *kept) {
      return **kept;
    }
    return key;
  };
}

std::variant<StoreGate::Caller, relay::RelayAnswer> StoreGate::Check(const relay::SignedCallSpec& spec,
                                                                     const Object& body) const {
  const auto check = relay::CheckSignedCall(spec, body, deps_.audience, Now(), Keys());
  if (!check.ok()) {
    return check.refusal;
  }
  const std::string& account = check.call->account_id;
  const relay::RelayStanding said = deps_.standing ? deps_.standing(account) : relay::RelayStanding::kNotActive;
  auto settled = deps_.db->Settle(account, said);
  if (!settled) {
    return StoreFailed(settled.error().message);
  }
  if (settled->kind == AccountStanding::Kind::kGone) {
    return relay::RelayRefusal("not_registered", "this account has no standing here");
  }
  if (said != relay::RelayStanding::kNotActive) {
    if (const auto registration = deps_.registrations.Find(account)) {
      (void)deps_.db->KeepKey(account, registration->public_key);
    }
  }
  return Caller{account, *settled};
}

relay::RelayAnswer StoreRefusal(const char* code, const int status, Object body) {
  relay::RelayAnswer answer;
  answer.status = status;
  answer.code = code;
  if (!body.entries().contains("error")) {
    body.set("error", code);
  }
  answer.body = std::move(body);
  return answer;
}

relay::RelayAnswer StoreUnavailable(const char* reason) {
  Object body;
  body.set("reason", reason);
  return StoreRefusal(kStoreUnavailableCode, 503, std::move(body));
}

relay::RelayAnswer StoreFailed(const std::string& what) {
  return relay::RelayError(500, what);
}

} // namespace pp::node::store
