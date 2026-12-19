// The store's calls on the relay protocol (pp-specs contracts/relay/STORE.md § On the relay protocol) as core's client
// signs them: an account holds, lists and releases; a hold of a blob the node has needs no upload; the gates (not
// registered, grace, the link) and the refusals; reports of public blobs; the owner's revoke ending holds.
#include "node/store/RelayStore.h"

#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "core/crypto/SignedBytes.h"
#include "core/net/RelaySignBytes.h"
#include "core/net/RelayStoreSignPayload.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <chrono>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;
using namespace pp::node;
namespace fs = std::filesystem;

namespace {

constexpr int64_t kDay = 24LL * 3600 * 1000;
constexpr char kAudience[] = "QmTheRelaysPeerId";

struct Account {
  core::MlDsaKeyPair keys;
  std::string public_key;
  std::string id;
  explicit Account(const uint8_t seed) {
    keys = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, seed)).value();
    public_key = Base64Encode(TypedSigningPublicKey(keys.public_key).value());
    id = AccountIdFromMlDsaPublicKey(keys.public_key).value();
  }
  std::string Sign(const std::vector<uint8_t>& bytes) const {
    return Base64Encode(SignTyped(keys.secret_key, core::ByteVector(bytes.begin(), bytes.end())).value());
  }
};

BlobId IdOf(uint8_t seed) {
  return BlobId::Of(std::vector<uint8_t>(seed, 0x5a));
}

class RelayStoreTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    dir_ = fs::temp_directory_path() /
           ("pp-relay-store-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto registrations = relay::RegistrationStore::Open((dir_ / "relay").string(), [this] { return now_; });
    ASSERT_TRUE(registrations);
    registration_store_ = std::shared_ptr<relay::RegistrationStore>(std::move(*registrations));
    Registered(owner_);
    Registered(alice_);
    Registered(bob_);
    standing_[owner_.id] = relay::RelayStanding::kActive;
    standing_[alice_.id] = relay::RelayStanding::kActive;
    standing_[bob_.id] = relay::RelayStanding::kActive;
    Build(store::StoreLimits{}, store::AnyoneBy::kOwner);
  }
  void TearDown() override {
    store_.reset();
    db_.reset();
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  void Build(store::StoreLimits limits, store::AnyoneBy anyone_by) {
    router_ = relay::RelayCallRouter();
    store_.reset();
    db_.reset();
    store::StoreDb::Options options;
    options.limits = limits;
    options.clock = [this] { return now_; };
    auto db = store::StoreDb::Open((dir_ / "store").string(), std::move(options));
    ASSERT_TRUE(db) << db.error().message;
    db_ = std::shared_ptr<store::StoreDb>(std::move(*db));
    relay::RelayRegistrations registrations(
        registration_store_,
        relay::RelayRegistrations::Options{
            .audience = kAudience, .relay_id = "relay:x", .owner = owner_.id, .clock = [this] { return now_; }});
    store_ = std::make_unique<store::RelayStore>(
        store::RelayStore::Deps{.db = db_,
                                .registrations = registrations,
                                .standing =
                                    [this](const std::string& account) {
                                      const auto it = standing_.find(account);
                                      return it == standing_.end() ? relay::RelayStanding::kNotActive : it->second;
                                    },
                                .audience = kAudience,
                                .owner = owner_.id,
                                .anyone_by = anyone_by,
                                .direct = [this](pp::amp::LinkHandle) { return direct_; },
                                .fill_usage = {},
                                .clock = [this] { return now_; }});
    store_->AddTo(router_);
    registrations.AddCalls(router_);
    store_->FollowRevokes();
  }

  void Registered(const Account& account) {
    relay::Registration r;
    r.account_id = account.id;
    r.registration_id = "reg-" + account.id;
    r.public_key = account.public_key;
    r.kem_public_key = "k";
    r.registered_at_ms = now_;
    r.expires_at_ms = now_ + 90 * kDay;
    ASSERT_TRUE(registration_store_->PutRegistration(r));
  }

  relay::RelayAnswer Call(const std::string& op, const Object& body) {
    Object frame;
    frame.set("op", op);
    frame.set("body", body);
    const std::string text = DumpJson(frame);
    return router_.Route("QmCaller", {text.begin(), text.end()});
  }

  void Envelope(Object& body, const std::string& signature) {
    body.set("sign_version", int64_t{4});
    body.set("audience", kAudience);
    body.set("timestamp", now_);
    body.set("signature", signature);
  }

  relay::RelayAnswer Hold(const Account& who, const BlobId& id, uint64_t length, int64_t until,
                          StoreRead read = StoreRead::kAccounts) {
    Object body;
    body.set("account_id", who.id);
    body.set("blob_id", id.ToString());
    body.set("byte_length", static_cast<int64_t>(length));
    body.set("until", until);
    body.set("read", std::string(StoreReadName(read)));
    Envelope(body, who.Sign(BuildStoreHoldSignBytes(kAudience, who.id, id, length, until, read, now_)));
    return Call("store-hold", body);
  }

  relay::RelayAnswer Release(const Account& who, const BlobId& id) {
    Object body;
    body.set("account_id", who.id);
    body.set("blob_id", id.ToString());
    Envelope(body, who.Sign(BuildStoreReleaseSignBytes(kAudience, who.id, id, now_)));
    return Call("store-release", body);
  }

  relay::RelayAnswer List(const Account& who, const std::string& after = {}, uint64_t limit = 100) {
    Object body;
    body.set("account_id", who.id);
    body.set("after", after);
    body.set("limit", static_cast<int64_t>(limit));
    Envelope(body, who.Sign(BuildStoreListSignBytes(kAudience, who.id, after, limit, now_)));
    return Call("store-list", body);
  }

  relay::RelayAnswer RevokeInvite(const Account& invitee, const int64_t delete_mail) {
    Object body;
    body.set("account_id", owner_.id);
    body.set("invitee_account_id", invitee.id);
    body.set("delete_mail", delete_mail);
    Envelope(body, owner_.Sign(BuildRelayCallBytes(
                       "pp-browser:relay-invite-revoke", kAudience, {}, [&](SignedBytesWriter& out) {
                         out.Utf8(owner_.id).Utf8(invitee.id).U8(static_cast<uint8_t>(delete_mail)).I64(now_);
                       })));
    return Call("invite-revoke", body);
  }

  relay::RelayAnswer Report(const BlobId& id, const std::string& reason) {
    Object body;
    body.set("blob_id", id.ToString());
    body.set("reason", reason);
    return Call("store-report", body);
  }

  StoreListPage Page(const Account& who) {
    const auto answer = List(who);
    EXPECT_EQ(answer.status, 200) << answer.code;
    auto page = StoreListPageFromJson(answer.body);
    EXPECT_TRUE(page) << (page ? "" : page.error().message);
    return page ? *page : StoreListPage{};
  }

  void LandAll(const BlobId& id) {
    auto blob = db_->Blob(id);
    ASSERT_TRUE(blob && *blob);
    for (uint64_t i = 0; i < (*blob)->chunk_count; ++i) {
      ASSERT_TRUE(db_->ChunkLanded(id, i));
    }
  }

  fs::path dir_;
  int64_t now_ = 1796169600000;
  bool direct_ = true;
  Account owner_{1};
  Account alice_{2};
  Account bob_{3};
  Account stranger_{4};
  std::map<std::string, relay::RelayStanding> standing_;
  std::shared_ptr<relay::RegistrationStore> registration_store_;
  std::shared_ptr<store::StoreDb> db_;
  std::unique_ptr<store::RelayStore> store_;
  relay::RelayCallRouter router_;
};

TEST_F(RelayStoreTest, AnAccountHoldsListsAndReleases) {
  const BlobId id = IdOf(10);
  auto held = Hold(alice_, id, 10, now_ + kDay);
  ASSERT_EQ(held.status, 200) << held.code << " " << DumpJson(held.body);
  auto answer = StoreHoldAnswerFromJson(held.body);
  ASSERT_TRUE(answer);
  EXPECT_EQ(answer->state, StoreState::kPending);
  EXPECT_EQ(answer->chunk_count, 1u);
  ASSERT_EQ(answer->need.size(), 1u);

  StoreListPage page = Page(alice_);
  ASSERT_EQ(page.holds.size(), 1u);
  EXPECT_EQ(page.holds[0].blob_id, id);
  EXPECT_EQ(page.holds[0].need_count, std::optional<uint64_t>(1));
  EXPECT_EQ(page.usage.bytes_held, 10u);
  EXPECT_EQ(page.usage.holds, 1u);
  EXPECT_EQ(page.usage.standing, "active");
  EXPECT_TRUE(page.usage.serving);
  EXPECT_FALSE(page.usage.anyone_allowed); // anyone_by owner
  EXPECT_EQ(page.usage.quota_bytes, store::StoreLimits{}.quota_bytes);

  EXPECT_EQ(Release(alice_, id).status, 200);
  EXPECT_EQ(Release(alice_, id).status, 200); // releasing what isn't held succeeds
  EXPECT_TRUE(Page(alice_).holds.empty());
}

TEST_F(RelayStoreTest, AHoldOfABlobTheNodeHasNeedsNoUploadAndAnyLink) {
  const BlobId id = IdOf(10);
  ASSERT_EQ(Hold(alice_, id, 10, now_ + kDay).status, 200);
  LandAll(id);
  direct_ = false;
  auto held = Hold(bob_, id, 10, now_ + 2 * kDay);
  ASSERT_EQ(held.status, 200) << held.code;
  auto answer = StoreHoldAnswerFromJson(held.body);
  ASSERT_TRUE(answer);
  EXPECT_EQ(answer->state, StoreState::kComplete);
  EXPECT_TRUE(answer->need.empty());
}

TEST_F(RelayStoreTest, AHoldThatNeedsAnUploadIsRefusedOnARelayedLink) {
  direct_ = false;
  auto held = Hold(alice_, IdOf(10), 10, now_ + kDay);
  EXPECT_EQ(held.status, 503);
  EXPECT_EQ(held.code, "store_unavailable");
  EXPECT_EQ(held.body.getString("reason"), std::optional<std::string>("relayed"));
  StoreListPage page = Page(alice_);
  EXPECT_FALSE(page.usage.serving);
  EXPECT_EQ(page.usage.why_not, "relayed");
}

TEST_F(RelayStoreTest, TheGates) {
  // Not registered here, and never kept anything: not_registered (its key is not known either).
  auto held = Hold(stranger_, IdOf(10), 10, now_ + kDay);
  EXPECT_EQ(held.status, 403);
  EXPECT_EQ(held.code, "not_registered");

  // A signature that does not verify.
  Object body;
  body.set("account_id", alice_.id);
  body.set("blob_id", IdOf(10).ToString());
  body.set("byte_length", int64_t{10});
  body.set("until", now_ + kDay);
  body.set("read", "accounts");
  Envelope(body, bob_.Sign(BuildStoreHoldSignBytes(kAudience, alice_.id, IdOf(10), 10, now_ + kDay,
                                                   StoreRead::kAccounts, now_)));
  EXPECT_EQ(Call("store-hold", body).status, 401);

  // An id of a scheme this relay does not know.
  std::array<uint8_t, kBlobIdBytes> raw{};
  raw[0] = 2;
  const BlobId newer = *BlobId::FromRaw(raw);
  held = Hold(alice_, newer, 10, now_ + kDay);
  EXPECT_EQ(held.code, "relay_upgrade_required");
}

TEST_F(RelayStoreTest, InGraceAnAccountListsShortensAndReleasesButAddsNothing) {
  const BlobId id = IdOf(10);
  ASSERT_EQ(Hold(alice_, id, 10, now_ + 10 * kDay).status, 200);
  LandAll(id);
  ASSERT_EQ(List(alice_).status, 200); // seen active: marked, its key kept

  // Its registration ends: the relay forgets it; the store keeps its key for the grace.
  ASSERT_TRUE(registration_store_->DeleteRegistration(alice_.id, "reg-" + alice_.id));
  standing_[alice_.id] = relay::RelayStanding::kNotActive;
  StoreListPage page = Page(alice_);
  EXPECT_EQ(page.usage.standing, "grace");
  EXPECT_EQ(page.usage.grace_until, now_ + 30 * kDay);
  ASSERT_EQ(page.holds.size(), 1u);

  EXPECT_EQ(Hold(alice_, id, 10, now_ + 5 * kDay).status, 200); // shorten
  auto refused = Hold(alice_, id, 10, now_ + 6 * kDay);
  EXPECT_EQ(refused.status, 403);
  EXPECT_EQ(refused.code, "read_only");
  refused = Hold(alice_, IdOf(11), 11, now_ + kDay);
  EXPECT_EQ(refused.code, "read_only");
  EXPECT_EQ(Release(alice_, id).status, 200);

  now_ += 31 * kDay;
  EXPECT_EQ(List(alice_).code, "not_registered");
}

TEST_F(RelayStoreTest, Refusals) {
  store::StoreLimits limits;
  limits.quota_bytes = 100;
  limits.max_pending = 1;
  limits.max_hold_s = 7 * 24 * 3600;
  limits.max_total_bytes = 1000;
  Build(limits, store::AnyoneBy::kOwner);

  auto refused = Hold(alice_, IdOf(10), 10, 0);
  EXPECT_EQ(refused.code, "not_offered"); // no end under a limit
  refused = Hold(alice_, IdOf(10), 10, now_ + kDay, StoreRead::kAnyone);
  EXPECT_EQ(refused.code, "not_offered"); // only the owner may
  EXPECT_EQ(Hold(owner_, IdOf(10), 10, now_ + kDay, StoreRead::kAnyone).status, 200);
  LandAll(IdOf(10)); // not pending: the owner's next hold meets the budget, not the pending limit

  refused = Hold(alice_, IdOf(11), 101, now_ + kDay);
  EXPECT_EQ(refused.status, 413);
  EXPECT_EQ(refused.code, "blob_too_large");
  ASSERT_EQ(Hold(alice_, IdOf(12), 60, now_ + kDay).status, 200);
  refused = Hold(alice_, IdOf(13), 50, now_ + kDay);
  EXPECT_EQ(refused.code, "quota_exceeded");
  const Object* usage = refused.body.getObject("usage");
  ASSERT_NE(usage, nullptr);
  EXPECT_EQ(usage->getNonNegInt("bytes_held"), std::optional<uint64_t>(60));
  refused = Hold(alice_, IdOf(14), 10, now_ + kDay);
  EXPECT_EQ(refused.status, 429);
  EXPECT_EQ(refused.code, "pending_limit");
  refused = Hold(alice_, IdOf(12), 61, now_ + kDay);
  EXPECT_EQ(refused.code, "invalid_request"); // not the blob's length

  ASSERT_TRUE(db_->Withhold(IdOf(15)));
  refused = Hold(bob_, IdOf(15), 10, now_ + kDay);
  EXPECT_EQ(refused.status, 451);
  EXPECT_EQ(refused.code, "blob_withheld");

  refused = Hold(owner_, IdOf(16), 990, now_ + kDay);
  EXPECT_EQ(refused.code, "store_unavailable");
  EXPECT_EQ(refused.body.getString("reason"), std::optional<std::string>("full"));
}

TEST_F(RelayStoreTest, ListPagesAndAReportIsAlwaysAnswered) {
  for (uint8_t seed = 10; seed < 15; ++seed) {
    ASSERT_EQ(Hold(alice_, IdOf(seed), seed, now_ + kDay).status, 200);
    LandAll(IdOf(seed));
  }
  std::string after;
  size_t seen = 0;
  for (int pages = 0; pages < 5; ++pages) {
    const auto answer = List(alice_, after, 2);
    ASSERT_EQ(answer.status, 200);
    auto page = StoreListPageFromJson(answer.body);
    ASSERT_TRUE(page);
    seen += page->holds.size();
    if (page->next.empty()) {
      break;
    }
    after = page->next;
  }
  EXPECT_EQ(seen, 5u);
  EXPECT_EQ(List(alice_, {}, 501).code, "invalid_request");

  Object report;
  report.set("blob_id", IdOf(10).ToString());
  report.set("reason", "spam");
  EXPECT_EQ(Call("store-report", report).status, 200);
}

// STORE.md § Read by anyone: anyone may report a public blob, answered `{}` whatever it is; only a public blob's report
// reaches the operator; withholding it answers its reports, and a blob nobody holds takes its reports with it.
TEST_F(RelayStoreTest, AReportOfAPublicBlobReachesTheOperatorAndNoOtherDoes) {
  const BlobId open = IdOf(20);
  const BlobId closed = IdOf(21);
  ASSERT_EQ(Hold(owner_, open, 20, now_ + kDay, StoreRead::kAnyone).status, 200);
  ASSERT_EQ(Hold(alice_, closed, 21, now_ + kDay).status, 200);
  LandAll(open);
  LandAll(closed);

  for (const BlobId& id : {open, closed, IdOf(22)}) {
    const auto answer = Report(id, "not for here");
    EXPECT_EQ(answer.status, 200);
    EXPECT_TRUE(answer.body.empty()) << "a report reveals nothing";
  }
  Object junk;
  junk.set("blob_id", "not-an-id");
  EXPECT_EQ(Call("store-report", junk).status, 200);

  auto reports = db_->Reports(10).value();
  ASSERT_EQ(reports.size(), 1u) << "only the public blob's";
  EXPECT_EQ(reports[0].blob_id, open);
  EXPECT_EQ(reports[0].peer_id, "QmCaller");
  EXPECT_EQ(reports[0].reason, "not for here");
  EXPECT_EQ(db_->Totals()->reports, 1u);

  ASSERT_TRUE(db_->Withhold(open));
  EXPECT_TRUE(db_->Reports(10)->empty()) << "withholding answers them";
  EXPECT_TRUE(Report(open, "again").body.empty());
  EXPECT_TRUE(db_->Reports(10)->empty()) << "a withheld blob takes no more";

  ASSERT_TRUE(db_->Unwithhold(open));
  EXPECT_TRUE(Report(open, "and again").body.empty());
  ASSERT_EQ(db_->Reports(10)->size(), 1u);
  ASSERT_EQ(Release(owner_, open).status, 200);
  ASSERT_TRUE(db_->TakeUnheld());
  EXPECT_TRUE(db_->Reports(10)->empty()) << "gone with the blob";
}

// NODE_RELAY_RECORDS.md § Revoke: delete_mail 1 ends the invitee's holds at once; 0 leaves them to its grace.
TEST_F(RelayStoreTest, TheOwnersRevokeWithDeleteEndsTheInviteesHoldsAtOnce) {
  ASSERT_EQ(Hold(alice_, IdOf(10), 10, now_ + 10 * kDay).status, 200);
  ASSERT_EQ(Hold(bob_, IdOf(11), 11, now_ + 10 * kDay).status, 200);
  LandAll(IdOf(10));
  LandAll(IdOf(11));
  ASSERT_EQ(List(alice_).status, 200); // seen active: a grace is due if it stops
  ASSERT_EQ(List(bob_).status, 200);

  ASSERT_EQ(RevokeInvite(bob_, 0).status, 200);
  EXPECT_EQ(db_->UseOf(bob_.id)->holds, 1u) << "without delete: kept for its grace";
  ASSERT_EQ(RevokeInvite(alice_, 1).status, 200);
  EXPECT_EQ(db_->UseOf(alice_.id)->holds, 0u) << "deleted now";
  standing_[alice_.id] = relay::RelayStanding::kNotActive;
  EXPECT_EQ(List(alice_).code, "not_registered") << "and no grace after it";
  standing_[bob_.id] = relay::RelayStanding::kNotActive; // collect-only reads as not active
  EXPECT_EQ(Page(bob_).usage.standing, "grace");
}

} // namespace
