#include "node/store/RelayStore.h"

#include "StoreGate.h"
#include "node/relay/RelaySignedCall.h"

#include "common/Logger.h"
#include "core/net/RelaySignBytes.h"
#include "core/net/RelayStoreSignPayload.h"

#include <algorithm>
#include <utility>
#include <variant>

namespace pp::node::store {
using namespace ::pp::core;
namespace {

using relay::RelayAnswer;

auto Log() {
  return logging::getLogger("pp-node");
}

RelayAnswer Ok(Object body = {}) {
  RelayAnswer answer;
  answer.body = std::move(body);
  return answer;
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
  StoreGate gate;

  using Caller = StoreGate::Caller;

  int64_t Now() const { return gate.Now(); }

  bool Direct(const relay::RelayCaller& caller) const { return !deps.direct || deps.direct(caller.link); }

  bool IsOwner(const std::string& account) const { return gate.IsOwner(account); }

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

  std::variant<Caller, RelayAnswer> Check(const relay::SignedCallSpec& spec, const Object& body) const {
    return gate.Check(spec, body);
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
        return StoreFailed(blob.error().message);
      }
      if (!*blob || (*blob)->state != StoreState::kComplete) {
        return StoreUnavailable("relayed");
      }
    }
    auto held = deps.db->Hold(ask);
    if (!held) {
      return StoreFailed(held.error().message);
    }
    switch (held->refusal) {
      case HoldRefusal::kNone:
        return Ok(StoreHoldAnswerToJson(held->answer));
      case HoldRefusal::kInvalidRequest:
        return relay::RelayRefusal("invalid_request", "a length that is not the blob's, of 0, or an until not ahead");
      case HoldRefusal::kBlobTooLarge:
        return StoreRefusal(kBlobTooLargeCode, 413);
      case HoldRefusal::kQuotaExceeded: {
        Object refusal;
        refusal.set("usage", StoreUsageToJson(UsageOf(caller, via)));
        return StoreRefusal(kQuotaExceededCode, 413, std::move(refusal));
      }
      case HoldRefusal::kPendingLimit:
        return StoreRefusal(kPendingLimitCode, 429);
      case HoldRefusal::kReadOnly:
        return StoreRefusal(kReadOnlyCode, 403);
      case HoldRefusal::kNotOffered:
        return StoreRefusal(kNotOfferedCode, 403);
      case HoldRefusal::kBlobWithheld:
        return StoreRefusal(kBlobWithheldCode, 451);
      case HoldRefusal::kFull:
        return StoreUnavailable("full");
    }
    return StoreFailed("an unknown refusal");
  }

  RelayAnswer Release(const Object& body) const {
    auto checked = Check(ReleaseSpec(), body);
    if (auto* refused = std::get_if<RelayAnswer>(&checked)) {
      return std::move(*refused);
    }
    if (auto released = deps.db->Release(std::get<Caller>(checked).account, *IdIn(body)); !released) {
      return StoreFailed(released.error().message);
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
      return StoreFailed(page.error().message);
    }
    StoreListPage answer;
    answer.holds = std::move(page->rows);
    answer.next = page->next ? page->next->ToString() : std::string();
    answer.usage = UsageOf(caller, via);
    return Ok(StoreListPageToJson(answer));
  }

  // Answered `{}` always, whatever the blob, so a report reveals nothing (STORE.md § Read by anyone); only a public
  // blob's report is kept, bounded per peer (StoreDb::Report).
  RelayAnswer Report(const std::string& peer_id, const Object& body) const {
    const auto id = IdIn(body);
    if (!id || !id->known()) {
      return Ok();
    }
    const auto kept = deps.db->Report(*id, peer_id, body.getString("reason").value_or(""));
    if (!kept) {
      Log().warning << "store: keeping a report of " << id->ToString() << ": " << kept.error().message;
    } else if (*kept) {
      Log().info << "store: a report of public blob " << id->ToString() << " waits for the operator";
    }
    return Ok();
  }

  void Revoked(const std::string& invitee, const bool delete_now) const {
    if (!delete_now) {
      return; // collect-only: not active, so its grace starts at the next settle
    }
    if (auto purged = deps.db->Purge(invitee); !purged) {
      Log().error << "store: ending a revoked invitee's holds: " << purged.error().message;
    } else if (*purged > 0) {
      Log().info << "store: the owner's revoke ended " << *purged << " hold(s) of " << invitee;
    }
  }
};

namespace {

StoreGate GateOf(const RelayStore::Deps& deps) {
  return StoreGate(StoreGate::Deps{.db = deps.db,
                                   .registrations = deps.registrations,
                                   .standing = deps.standing,
                                   .audience = deps.audience,
                                   .owner = deps.owner,
                                   .clock = deps.clock});
}

} // namespace

RelayStore::RelayStore(Deps deps) : state_(std::make_shared<State>(State{deps, GateOf(deps)})) {}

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
             [state = state_](const std::string& peer_id, const Object& body) { return state->Report(peer_id, body); });
}

void RelayStore::FollowRevokes() const {
  // Weak: the state holds the registrations, which keep the hook.
  state_->deps.registrations.AddOnInviteRevoked(
      [weak = std::weak_ptr<State>(state_)](const std::string& invitee, const bool delete_now) {
        if (const auto state = weak.lock()) {
          state->Revoked(invitee, delete_now);
        }
      });
}

std::string_view AnyoneByName(const AnyoneBy anyone_by) {
  switch (anyone_by) {
    case AnyoneBy::kOwner:
      return "owner";
    case AnyoneBy::kAccounts:
      return "accounts";
    default:
      return "nobody";
  }
}

core::RelayStoreLimits OfferedStoreLimits(const StoreLimits& limits, const AnyoneBy anyone_by) {
  return core::RelayStoreLimits{.quota_bytes = limits.quota_bytes,
                                .max_blob_bytes = limits.max_blob_bytes
                                                      ? std::min(limits.max_blob_bytes, limits.quota_bytes)
                                                      : limits.quota_bytes,
                                .max_hold_s = static_cast<uint64_t>(limits.max_hold_s),
                                .max_pending = limits.max_pending,
                                .pending_s = static_cast<uint64_t>(limits.pending_s),
                                .read_bytes_per_day = limits.read_bytes_per_day,
                                .anyone_by = std::string(AnyoneByName(anyone_by))};
}

} // namespace pp::node::store
