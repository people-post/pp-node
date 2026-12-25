#include "node/mailbox/MailboxCalls.h"

#include "node/relay/RelaySignedCall.h"

#include "amp/link/RequestServer.h"
#include "common/ValueJson.h"

#include "core/base/Iso8601.h"
#include "common/Utilities.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "core/error/AppError.h"
#include "core/people/AccountCard.h"
#include "core/people/RelayGrantSigner.h"
#include "core/net/certificate/NodeRelayRecords.h"

#include <algorithm>
#include <charconv>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

namespace pp::node::mailbox {
using namespace ::pp::core;
namespace {

constexpr int64_t kHourMs = 60LL * 60 * 1000;

std::string Text(const Object& body, const char* key) {
  return body.getString(key).value_or("");
}

Object RecordJson(const MailRecord& record) {
  Object json;
  json.set("sender_account_id", record.sender_account_id);
  json.set("stream_id", record.stream_id);
  json.set("index_key", static_cast<int64_t>(record.index_key));
  json.set("blob_b64", Base64Encode(record.body));
  json.set("created_at", record.created_at_ms);
  return json;
}

/** The account a typed signing key (base64) names; empty when it does not read. */
std::string AccountOfKey(const std::string& typed_b64) {
  const core::TypedRead key = core::ReadTypedBlobB64(crypto::BlobKind::kSignaturePublicKey, typed_b64, "sender key");
  if (!key.ok()) {
    return {};
  }
  return AccountIdFromMlDsaPublicKey(key.raw).valueOr("");
}

/** Sliding counts over a window, per key. */
class WindowQuota {
public:
  explicit WindowQuota(const int64_t window_ms) : window_ms_(window_ms) {}
  bool Has(const std::string& key, const size_t limit, const int64_t now) {
    auto& times = Prune(key, now);
    return times.size() < limit;
  }
  void Count(const std::string& key, const int64_t now) { times_[key].push_back(now); }

private:
  std::deque<int64_t>& Prune(const std::string& key, const int64_t now) {
    auto& times = times_[key];
    while (!times.empty() && times.front() <= now - window_ms_) {
      times.pop_front();
    }
    return times;
  }
  int64_t window_ms_;
  std::map<std::string, std::deque<int64_t>> times_;
};

} // namespace

std::string EncodeCursor(const uint64_t seq) {
  const std::string text = "c1:" + std::to_string(seq);
  return Base64UrlEncode(core::ByteVector(text.begin(), text.end()));
}

uint64_t DecodeCursor(const std::string& cursor) {
  if (cursor.empty()) {
    return 0;
  }
  const auto bytes = Base64UrlDecode(cursor);
  if (!bytes) {
    return 0;
  }
  const std::string text(bytes->begin(), bytes->end());
  if (text.rfind("c1:", 0) != 0 || text.size() < 4 || text.size() > 18) {
    return 0;
  }
  uint64_t seq = 0;
  const auto [end, ec] = std::from_chars(text.data() + 3, text.data() + text.size(), seq);
  return ec == std::errc() && end == text.data() + text.size() ? seq : 0;
}

struct MailboxCalls::State : std::enable_shared_from_this<MailboxCalls::State> {
  explicit State(Deps d) : deps(std::move(d)) {}

  Deps deps;
  mutable std::mutex mu;
  mutable WindowQuota pair_quota{kHourMs};
  mutable WindowQuota recipient_quota{kHourMs};
  mutable WindowQuota sender_rate{60 * 1000};
  mutable WindowQuota unverified_rate{60 * 1000};
  /** Each account's watches, held here until their channels close (OnClosed drops them), or EndWatches. */
  mutable std::map<std::string, std::vector<std::shared_ptr<pp::amp::ServedReply>>> watches;
  /** EndWatches ran: a watch is answered, not held. */
  mutable bool watches_ended = false;

  int64_t Now() const { return deps.clock ? deps.clock() : util::NowUnixMs(); }

  /** A recipient that takes mail here, or the refusal sending the sender to its next relay. */
  std::optional<relay::RelayAnswer> RecipientRefusal(const std::string& recipient) const {
    if (!deps.registrations.TakesMail(recipient)) {
      return relay::RelayRefusal("recipient_not_registered", "Recipient is not registered on this relay");
    }
    return std::nullopt;
  }

  /** The send's signer: a sender registered here, or one that sent its key (which must be its account's). */
  relay::CallerKey SenderKey() const {
    return [this](const std::string& sender, const Object& body) -> std::variant<std::string, relay::RelayAnswer> {
      const std::string recipient = Text(body, "recipient_account_id");
      // Before the signature work, as the HTTPS relay: a send to nobody costs no verification.
      if (recipient != sender) {
        if (auto refused = RecipientRefusal(recipient)) {
          return *refused;
        }
      }
      const std::string sent = Text(body, "sender_public_key_b64");
      if (!sent.empty() && AccountOfKey(sent) != sender) {
        return relay::RelayError(401, "sender_public_key_b64 is not the sender's key");
      }
      if (const auto registered = deps.registrations.Find(sender)) {
        return registered->public_key;
      }
      if (sent.empty()) {
        return relay::RelayRefusal("sender_key_required",
                                   "sender_public_key_b64 is required for a sender not registered here");
      }
      return sent;
    };
  }

  /** A grant from the recipient makes the sender a contact; a grant that does not hold refuses the send. */
  std::variant<bool, relay::RelayAnswer> Contact(const std::string& sender, const std::string& recipient,
                                                 const Object& body, const int64_t now) const {
    if (sender == recipient) {
      return true;
    }
    const Object* grant = body.getObject("grant");
    if (!grant) {
      return false;
    }
    const auto recipient_registration = deps.registrations.Find(recipient);
    if (!recipient_registration) {
      return relay::RelayRefusal("recipient_not_registered");
    }
    if (const auto read = RelayGrantFromJson(*grant); read && read->expires_at <= now) {
      return relay::RelayRefusal("grant_expired", "The grant has expired");
    }
    auto received = ReceiveRelayGrant(*grant, recipient, sender, recipient_registration->public_key, now);
    if (!received) {
      if (AppError::IsNewerFormat(received.error())) {
        return relay::RelayRefusal("relay_upgrade_required",
                                   "The grant is newer than this relay reads; the relay needs an update");
      }
      return relay::RelayRefusal("invalid_grant", "The grant does not hold for this send");
    }
    return true;
  }

  /** A stranger pays the recipient's floor (refused: no payment rails yet) or fits its first-contact quotas. */
  std::optional<relay::RelayAnswer> AdmitStranger(const std::string& sender, const std::string& recipient,
                                                  const int64_t now) const {
    int64_t floor = 0;
    if (const auto registration = deps.registrations.Find(recipient);
        registration && !registration->account_card.empty()) {
      if (const auto json = TryParseObject(registration->account_card)) {
        if (const auto card = AccountCardFromJson(*json)) {
          floor = card->initiation_floor;
        }
      }
    }
    if (floor > 0) {
      relay::RelayAnswer answer =
          relay::RelayRefusal("payment_required", "The recipient charges strangers to open a conversation");
      answer.body.set("initiation_floor", floor);
      return answer;
    }
    const std::lock_guard<std::mutex> lock(mu);
    const std::string pair = recipient + ":" + sender;
    if (!pair_quota.Has(pair, kStrangerPerPairPerHour, now) ||
        !recipient_quota.Has(recipient, kStrangerPerRecipientPerHour, now)) {
      return relay::RelayRefusal("stranger_quota_exceeded", "Rate limit exceeded");
    }
    pair_quota.Count(pair, now);
    recipient_quota.Count(recipient, now);
    return std::nullopt;
  }

  void Notify(const std::string& recipient) const {
    std::vector<std::shared_ptr<pp::amp::ServedReply>> open;
    {
      const std::lock_guard<std::mutex> lock(mu);
      if (const auto it = watches.find(recipient); it != watches.end()) {
        open = it->second;
      }
    }
    Object mail;
    mail.set("op", "mail");
    const std::string text = DumpJson(mail);
    for (const auto& watch : open) {
      (void)watch->Send({text.begin(), text.end()});
    }
  }

  relay::RelayAnswer Send(const std::string& peer_id, const Object& body) const {
    const int64_t now = Now();
    const auto check =
        relay::CheckSignedCall(*relay::RelaySignedCallSpec("send"), body, deps.audience, now, SenderKey());
    if (!check.ok()) {
      return check.refusal;
    }
    const std::string& sender = check.call->account_id;
    {
      // The HTTPS relay's send limits: per sender, and per peer for senders not registered here.
      const std::lock_guard<std::mutex> lock(mu);
      const bool unverified = !deps.registrations.Find(sender).has_value();
      if (!sender_rate.Has(sender, kSendsPerAccountPerMinute, now) ||
          (unverified && !unverified_rate.Has(peer_id, kUnverifiedSendsPerPeerPerMinute, now))) {
        return relay::RelayRefusal("rate_limited", "Rate limit exceeded");
      }
      sender_rate.Count(sender, now);
      if (unverified) {
        unverified_rate.Count(peer_id, now);
      }
    }
    const std::string recipient = Text(body, "recipient_account_id");
    if (sender == recipient && !deps.registrations.TakesMail(recipient)) {
      return relay::RelayRefusal("recipient_not_registered", "Recipient is not registered on this relay");
    }
    const auto blob = Base64Decode(Text(body, "blob_b64"));
    if (!blob || blob->empty()) {
      return relay::RelayError(400, "blob_b64 is missing or not base64");
    }
    if (blob->size() > kMaxRecordBytes) {
      return relay::RelayError(400, "blob_b64 exceeds max size");
    }
    auto contact = Contact(sender, recipient, body, now);
    if (auto* refusal = std::get_if<relay::RelayAnswer>(&contact)) {
      return *refusal;
    }
    if (!std::get<bool>(contact)) {
      if (auto refused = AdmitStranger(sender, recipient, now)) {
        return *refused;
      }
    }
    MailRecord record;
    record.sender_account_id = sender;
    record.stream_id = Text(body, "stream_id");
    record.index_key = body.getNonNegInt("index_key").value_or(0);
    record.body = *blob;
    record.urgent = body.getIf<bool>("urgent").value_or(false);
    const int64_t ttl_s = body.getIf<int64_t>("ttl_s").value_or(0);
    auto put = deps.store->Put(recipient, record, ttl_s > 0 ? ttl_s * 1000 : 0);
    if (!put) {
      return relay::RelayError(500, put.error().message);
    }
    switch (put->outcome) {
      case MailboxStore::PutOutcome::FullRecords:
      case MailboxStore::PutOutcome::FullBytes:
        return relay::RelayRefusal("busy", "The recipient's mailbox here is full");
      case MailboxStore::PutOutcome::FullNode:
        return relay::RelayRefusal("busy", "This relay's mailbox is full");
      case MailboxStore::PutOutcome::Stored:
        if (sender != recipient) {
          Notify(recipient);
        }
        break;
      case MailboxStore::PutOutcome::Duplicate:
        break;
    }
    relay::RelayAnswer answer;
    answer.body.set("success", true);
    return answer;
  }

  /**
   * The owner revoked the account here (NR008): its waiting mail is still served, and the answer says so, so the app
   * can tell its user (and stop sending through this relay) at once.
   */
  void SetMembership(relay::RelayAnswer& answer, const std::string& account_id) const {
    if (deps.registrations.Revoked(account_id)) {
      ::pp::core::SetRelayMembership(answer.body, ::pp::core::RelayMembership::kRevoked);
    }
  }

  relay::RelayAnswer Poll(const Object& body) const {
    const int64_t now = Now();
    const auto check = relay::CheckSignedCall(*relay::RelaySignedCallSpec("poll_inbox"), body, deps.audience, now,
                                              deps.registrations.Keys());
    if (!check.ok()) {
      return check.refusal;
    }
    const uint64_t after = DecodeCursor(Text(body, "cursor"));
    auto page = deps.store->Poll(check.call->account_id, after, kPollMaxRecords, kPageBodyBudgetBytes);
    if (!page) {
      return relay::RelayError(500, page.error().message);
    }
    std::vector<Value> messages;
    for (const MailRecord& record : page->records) {
      messages.push_back(ObjectValue(RecordJson(record)));
    }
    relay::RelayAnswer answer;
    answer.body.set("messages", Object::array(std::move(messages)));
    if (page->next_after > 0) {
      answer.body.set("next_cursor", EncodeCursor(page->next_after));
    }
    answer.body.set("server_time", now);
    SetMembership(answer, check.call->account_id);
    return answer;
  }

  relay::RelayAnswer Ack(const Object& body) const {
    const auto check = relay::CheckSignedCall(*relay::RelaySignedCallSpec("ack_inbox"), body, deps.audience, Now(),
                                              deps.registrations.Keys());
    if (!check.ok()) {
      return check.refusal;
    }
    // Siblings share one mailbox, so it deletes nothing: it marks the account's records up to the cursor read, and
    // only those make room when the mailbox is full. A cursor it cannot read marks nothing.
    if (auto marked = deps.store->Ack(check.call->account_id, DecodeCursor(Text(body, "cursor"))); !marked) {
      return relay::RelayError(500, marked.error().message);
    }
    relay::RelayAnswer answer;
    answer.body.set("deleted", int64_t{0});
    return answer;
  }

  relay::RelayAnswer Clear(const Object& body) const {
    const auto check = relay::CheckSignedCall(*relay::RelaySignedCallSpec("clear_inbox"), body, deps.audience, Now(),
                                              deps.registrations.Keys());
    if (!check.ok()) {
      return check.refusal;
    }
    const auto before = ParseIso8601UnixMs(Text(body, "before_created_at"));
    if (!before) {
      return relay::RelayError(400, "before_created_at is not an ISO-8601 time");
    }
    auto deleted = deps.store->ClearBefore(check.call->account_id, *before);
    if (!deleted) {
      return relay::RelayError(500, deleted.error().message);
    }
    relay::RelayAnswer answer;
    answer.body.set("deleted", *deleted);
    return answer;
  }

  relay::RelayAnswer History(const Object& body) const {
    const int64_t now = Now();
    const auto check = relay::CheckSignedCall(*relay::RelaySignedCallSpec("stream_history"), body, deps.audience, now,
                                              deps.registrations.Keys());
    if (!check.ok()) {
      return check.refusal;
    }
    MailboxStore::StreamQuery query;
    query.sender_account_id = Text(body, "sender_account_id");
    query.stream_id = Text(body, "stream_id");
    query.min_index_key = body.getNonNegInt("min_index_key");
    query.max_index_key = body.getNonNegInt("max_index_key");
    query.limit = std::clamp<size_t>(body.getNonNegInt("limit").value_or(1), 1, kHistoryMaxLimit);
    query.descending = Text(body, "order") == "desc";
    relay::RelayAnswer answer;
    answer.body.set("stream_id", query.stream_id);
    answer.body.set("sender_account_id", query.sender_account_id);
    Object cursor;
    std::vector<Value> messages;
    bool more = false;
    std::optional<uint64_t> last;
    if (!query.min_index_key || !query.max_index_key || *query.min_index_key <= *query.max_index_key) {
      auto page = deps.store->Stream(check.call->account_id, query);
      if (!page) {
        return relay::RelayError(500, page.error().message);
      }
      size_t bytes = 0;
      more = page->more;
      for (const MailRecord& record : page->records) {
        if (bytes >= kPageBodyBudgetBytes) {
          more = true; // cut by size: continue right after the last record that fit
          break;
        }
        bytes += record.body.size();
        last = record.index_key;
        messages.push_back(ObjectValue(RecordJson(record)));
      }
    }
    const auto next = [&](const bool min_side) -> Value {
      if (!more || !last) {
        return Value();
      }
      if (query.descending) {
        if (min_side) {
          return query.min_index_key ? Value(static_cast<int64_t>(*query.min_index_key)) : Value();
        }
        return *last == 0 ? Value() : Value(static_cast<int64_t>(*last - 1));
      }
      if (!min_side) {
        return query.max_index_key ? Value(static_cast<int64_t>(*query.max_index_key)) : Value();
      }
      return *last == std::numeric_limits<uint64_t>::max() ? Value() : Value(static_cast<int64_t>(*last + 1));
    };
    cursor.set("next_min_index_key", next(true));
    cursor.set("next_max_index_key", next(false));
    answer.body.set("messages", Object::array(std::move(messages)));
    answer.body.set("has_more", more);
    answer.body.set("cursor", cursor);
    answer.body.set("server_time", now);
    return answer;
  }

  std::optional<relay::RelayAnswer> Watch(const Object& body,
                                          const std::shared_ptr<pp::amp::ServedReply>& reply) const {
    const auto check = relay::CheckSignedCall(*relay::RelaySignedCallSpec("watch"), body, deps.audience, Now(),
                                              deps.registrations.Keys());
    if (!check.ok()) {
      return check.refusal;
    }
    if (!reply->Hold()) {
      return relay::RelayRefusal("rate_limited", "Too many watches open");
    }
    const std::string& account = check.call->account_id;
    {
      const std::lock_guard<std::mutex> lock(mu);
      if (watches_ended) {
        // A final frame on the held channel, then its close.
        return relay::RelayRefusal("busy", "The mailbox is stopping");
      }
      watches[account].push_back(reply);
    }
    // Outside the lock: told at once when the channel ended already.
    reply->OnClosed([weak = weak_from_this(), account, gone = reply.get()]() {
      if (const auto self = weak.lock()) {
        self->DropWatch(account, gone);
      }
    });
    return std::nullopt;
  }

  void DropWatch(const std::string& account, const pp::amp::ServedReply* gone) const {
    const std::lock_guard<std::mutex> lock(mu);
    if (const auto it = watches.find(account); it != watches.end()) {
      std::erase_if(it->second, [gone](const auto& watch) { return watch.get() == gone; });
      if (it->second.empty()) {
        watches.erase(it);
      }
    }
  }
};

MailboxCalls::MailboxCalls(Deps deps) : state_(std::make_shared<State>(std::move(deps))) {}

void MailboxCalls::AddTo(relay::RelayCallRouter& router) const {
  const std::shared_ptr<const State> s = state_;
  router.Add("send", [s](const std::string& peer_id, const Object& body) { return s->Send(peer_id, body); });
  router.Add("poll_inbox", [s](const std::string&, const Object& body) { return s->Poll(body); });
  router.Add("ack_inbox", [s](const std::string&, const Object& body) { return s->Ack(body); });
  router.Add("clear_inbox", [s](const std::string&, const Object& body) { return s->Clear(body); });
  router.Add("stream_history", [s](const std::string&, const Object& body) { return s->History(body); });
  router.AddHeld("watch", [s](const std::string&, const Object& body,
                              const std::shared_ptr<pp::amp::ServedReply>& reply) { return s->Watch(body, reply); });
}

void MailboxCalls::DeleteMailOf(const std::string& account) const {
  (void)state_->deps.store->DeleteMailbox(account);
}

void MailboxCalls::EndWatches() const {
  std::map<std::string, std::vector<std::shared_ptr<pp::amp::ServedReply>>> ended;
  {
    const std::lock_guard<std::mutex> lock(state_->mu);
    state_->watches_ended = true;
    ended.swap(state_->watches);
  }
  for (const auto& [account, watches] : ended) {
    (void)account;
    for (const auto& watch : watches) {
      watch->Close();
    }
  }
}

size_t MailboxCalls::WatchingTotal() const {
  const std::lock_guard<std::mutex> lock(state_->mu);
  size_t open = 0;
  for (const auto& [account, watches] : state_->watches) {
    (void)account;
    open += watches.size();
  }
  return open;
}

size_t MailboxCalls::Watching(const std::string& account) const {
  const std::lock_guard<std::mutex> lock(state_->mu);
  const auto it = state_->watches.find(account);
  return it == state_->watches.end() ? 0 : it->second.size();
}

} // namespace pp::node::mailbox
