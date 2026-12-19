#include "node/store/RelayStore.h"

#include "node/relay/RelaySignedCall.h"

#include "core/net/RelaySignBytes.h"
#include "core/net/RelayStoreSignPayload.h"

#include <algorithm>
#include <utility>
#include <variant>

namespace pp::node::store {
using namespace ::pp::core;
namespace {

using relay::RelayAnswer;

/** A store refusal (STORE.md § Refusals): its status, its code, `{error}` and whatever else the body says. */
RelayAnswer Refuse(const char* code, const int status, Object body = {}) {
  RelayAnswer answer;
  answer.status = status;
  answer.code = code;
  if (!body.entries().contains("error")) {
    body.set("error", code);
  }
  answer.body = std::move(body);
  return answer;
}

RelayAnswer Unavailable(const char* reason) {
  Object body;
  body.set("reason", reason);
  return Refuse(kStoreUnavailableCode, 503, std::move(body));
}

RelayAnswer Ok(Object body = {}) {
  RelayAnswer answer;
  answer.body = std::move(body);
  return answer;
}

RelayAnswer Failed(const std::string& what) {
  return relay::RelayError(500, what);
}

std::optional<BlobId> IdIn(const Object& body) {
  return BlobId::Parse(body.getString("blob_id").value_or(""));
}

std::optional<int64_t> Timestamp(const Object& body) {
  return body.getIf<int64_t>("timestamp");
}

std::string Account(const Object& body) {
  return body.getString("account_id").value_or("");
}

const relay::SignedCallSpec& HoldSpec() {
  static const relay::SignedCallSpec spec{
      .domain = kRelayStoreHoldDomain,
      .caller_key = "account_id",
      .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
        const auto id = IdIn(body);
        const auto ts = Timestamp(body);
        const auto length = body.getNonNegInt("byte_length");
        const auto until = body.getIf<int64_t>("until");
        const auto read = StoreReadOf(body.getString("read").value_or(""));
        if (!id || !ts || !length || !until || *until < 0 || !read || Account(body).empty()) {
          return ByteVector{};
        }
        return ByteVector(BuildStoreHoldSignBytes(audience, Account(body), *id, *length, *until, *read, *ts, ext));
      }};
  return spec;
}

const relay::SignedCallSpec& ReleaseSpec() {
  static const relay::SignedCallSpec spec{
      .domain = kRelayStoreReleaseDomain,
      .caller_key = "account_id",
      .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
        const auto id = IdIn(body);
        const auto ts = Timestamp(body);
        if (!id || !ts || Account(body).empty()) {
          return ByteVector{};
        }
        return ByteVector(BuildStoreReleaseSignBytes(audience, Account(body), *id, *ts, ext));
      }};
  return spec;
}

const relay::SignedCallSpec& ListSpec() {
  static const relay::SignedCallSpec spec{
      .domain = kRelayStoreListDomain,
      .caller_key = "account_id",
      .bytes = [](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
        const auto ts = Timestamp(body);
        const auto limit = body.getNonNegInt("limit");
        if (!ts || !limit || Account(body).empty()) {
          return ByteVector{};
        }
        return ByteVector(
            BuildStoreListSignBytes(audience, Account(body), body.getString("after").value_or(""), *limit, *ts, ext));
      }};
  return spec;
}

} // namespace

struct RelayStore::State {
  Deps deps;

  int64_t Now() const { return deps.clock ? deps.clock() : deps.db->Now(); }

  bool Direct(const relay::RelayCaller& caller) const { return !deps.direct || deps.direct(caller.link); }

  bool IsOwner(const std::string& account) const { return deps.owner && *deps.owner == account; }

  bool AnyoneAllowed(const std::string& account) const {
    switch (deps.anyone_by) {
      case AnyoneBy::kAccounts:
        return true;
      case AnyoneBy::kOwner:
        return IsOwner(account);
      default:
        return false;
    }
  }

  /** The registration's key, or the one kept for the account's grace. */
  relay::CallerKey Keys() const {
    return [registered = deps.registrations.Keys(), db = deps.db](
               const std::string& account_id, const Object& body) -> std::variant<std::string, RelayAnswer> {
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

  struct Caller {
    std::string account;
    AccountStanding standing;
  };
  /** The signed call's check, then the account's standing; the refusal when either fails. */
  std::variant<Caller, RelayAnswer> Check(const relay::SignedCallSpec& spec, const Object& body) const {
    const auto check = relay::CheckSignedCall(spec, body, deps.audience, Now(), Keys());
    if (!check.ok()) {
      return check.refusal;
    }
    const std::string& account = check.call->account_id;
    const relay::RelayStanding said = deps.standing ? deps.standing(account) : relay::RelayStanding::kNotActive;
    auto settled = deps.db->Settle(account, said);
    if (!settled) {
      return Failed(settled.error().message);
    }
    if (settled->kind == AccountStanding::Kind::kGone) {
      return relay::RelayRefusal("not_registered", "this account has no standing here");
    }
    if (said != relay::RelayStanding::kNotActive) {
      if (const auto registration = deps.registrations.Find(account)) {
        (void)deps.db->KeepKey(account, registration->public_key);
      }
    }
    return Caller{account, *settled};
  }

  /** The account's `usage` (STORE.md § Limits), on the link `caller` came on. */
  StoreUsage UsageOf(const Caller& caller, const relay::RelayCaller& via) const {
    const StoreLimits& limits = deps.db->Limits();
    const bool owner = IsOwner(caller.account);
    StoreUsage usage;
    usage.quota_bytes =
        owner ? (limits.owner_quota_bytes ? limits.owner_quota_bytes : limits.max_total_bytes) : limits.quota_bytes;
    usage.max_blob_bytes =
        limits.max_blob_bytes ? std::min(limits.max_blob_bytes, usage.quota_bytes) : usage.quota_bytes;
    usage.max_hold_s = static_cast<uint64_t>(limits.max_hold_s);
    usage.max_pending = limits.max_pending;
    usage.pending_s = static_cast<uint64_t>(limits.pending_s);
    usage.read_bytes_per_day = owner ? 0 : limits.read_bytes_per_day;
    usage.grace_s = static_cast<uint64_t>(limits.grace_s);
    usage.anyone_allowed = AnyoneAllowed(caller.account);
    if (auto use = deps.db->UseOf(caller.account)) {
      usage.bytes_held = use->bytes_held;
      usage.holds = use->holds;
      usage.read_bytes_today = use->read_bytes_today;
    }
    const bool grace = caller.standing.kind == AccountStanding::Kind::kGrace;
    usage.standing = grace ? "grace" : "active";
    usage.grace_until = grace ? caller.standing.grace_until : 0;
    usage.reach = "unknown";
    if (deps.fill_usage) {
      deps.fill_usage(usage);
    }
    const auto full = deps.db->Full();
    if (!Direct(via)) {
      usage.why_not = "relayed";
    } else if (full && *full) {
      usage.why_not = "full";
    }
    usage.serving = usage.why_not.empty();
    return usage;
  }

  RelayAnswer Hold(const relay::RelayCaller& via, const Object& body) const {
    auto checked = Check(HoldSpec(), body);
    if (auto* refused = std::get_if<RelayAnswer>(&checked)) {
      return std::move(*refused);
    }
    const Caller caller = std::get<Caller>(checked);
    const BlobId id = *IdIn(body);
    if (!id.known()) {
      return relay::RelayRefusal("relay_upgrade_required", "a blob id of a scheme this relay does not know");
    }
    HoldAsk ask;
    ask.account_id = caller.account;
    ask.blob_id = id;
    ask.byte_length = *body.getNonNegInt("byte_length");
    ask.until = *body.getIf<int64_t>("until");
    ask.read = *StoreReadOf(body.getString("read").value_or(""));
    ask.owner = IsOwner(caller.account);
    ask.may_add = caller.standing.kind == AccountStanding::Kind::kActive;
    ask.anyone_allowed = AnyoneAllowed(caller.account);
    // A hold that needs an upload moves bytes next: on a direct or punched link only.
    if (!Direct(via)) {
      auto blob = deps.db->Blob(id);
      if (!blob) {
        return Failed(blob.error().message);
      }
      if (!*blob || (*blob)->state != StoreState::kComplete) {
        return Unavailable("relayed");
      }
    }
    auto held = deps.db->Hold(ask);
    if (!held) {
      return Failed(held.error().message);
    }
    switch (held->refusal) {
      case HoldRefusal::kNone:
        return Ok(StoreHoldAnswerToJson(held->answer));
      case HoldRefusal::kInvalidRequest:
        return relay::RelayRefusal("invalid_request", "a length that is not the blob's, of 0, or an until not ahead");
      case HoldRefusal::kBlobTooLarge:
        return Refuse(kBlobTooLargeCode, 413);
      case HoldRefusal::kQuotaExceeded: {
        Object refusal;
        refusal.set("usage", StoreUsageToJson(UsageOf(caller, via)));
        return Refuse(kQuotaExceededCode, 413, std::move(refusal));
      }
      case HoldRefusal::kPendingLimit:
        return Refuse(kPendingLimitCode, 429);
      case HoldRefusal::kReadOnly:
        return Refuse(kReadOnlyCode, 403);
      case HoldRefusal::kNotOffered:
        return Refuse(kNotOfferedCode, 403);
      case HoldRefusal::kBlobWithheld:
        return Refuse(kBlobWithheldCode, 451);
      case HoldRefusal::kFull:
        return Unavailable("full");
    }
    return Failed("an unknown refusal");
  }

  RelayAnswer Release(const Object& body) const {
    auto checked = Check(ReleaseSpec(), body);
    if (auto* refused = std::get_if<RelayAnswer>(&checked)) {
      return std::move(*refused);
    }
    if (auto released = deps.db->Release(std::get<Caller>(checked).account, *IdIn(body)); !released) {
      return Failed(released.error().message);
    }
    return Ok();
  }

  RelayAnswer List(const relay::RelayCaller& via, const Object& body) const {
    auto checked = Check(ListSpec(), body);
    if (auto* refused = std::get_if<RelayAnswer>(&checked)) {
      return std::move(*refused);
    }
    const Caller caller = std::get<Caller>(checked);
    const uint64_t limit = *body.getNonNegInt("limit");
    if (limit == 0 || limit > kStoreListMaxLimit) {
      return relay::RelayRefusal("invalid_request", "a list asks for 1 to 500 rows");
    }
    const std::string after_text = body.getString("after").value_or("");
    std::optional<BlobId> after;
    if (!after_text.empty()) {
      after = BlobId::Parse(after_text);
      if (!after) {
        return relay::RelayRefusal("invalid_request", "after is not a blob id");
      }
    }
    auto page = deps.db->List(caller.account, after, static_cast<size_t>(limit));
    if (!page) {
      return Failed(page.error().message);
    }
    StoreListPage answer;
    answer.holds = std::move(page->rows);
    answer.next = page->next ? page->next->ToString() : std::string();
    answer.usage = UsageOf(caller, via);
    return Ok(StoreListPageToJson(answer));
  }

  RelayAnswer Report(const Object& body) const {
    // Answered `{}` always, whatever the blob (STORE.md: a report reveals nothing); kept in step 6.
    (void)body;
    return Ok();
  }
};

RelayStore::RelayStore(Deps deps) : state_(std::make_shared<State>(State{std::move(deps)})) {}

void RelayStore::AddTo(relay::RelayCallRouter& router) const {
  router.AddLinked(
      std::string(relay_op::kStoreHold),
      [state = state_](const relay::RelayCaller& via, const Object& body) { return state->Hold(via, body); });
  router.Add(std::string(relay_op::kStoreRelease),
             [state = state_](const std::string&, const Object& body) { return state->Release(body); });
  router.AddLinked(
      std::string(relay_op::kStoreList),
      [state = state_](const relay::RelayCaller& via, const Object& body) { return state->List(via, body); });
  router.Add(std::string(relay_op::kStoreReport),
             [state = state_](const std::string&, const Object& body) { return state->Report(body); });
}

} // namespace pp::node::store
