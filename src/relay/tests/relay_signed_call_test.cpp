// The relay's check of a signed call (pp-specs contracts/relay/PROTOCOL.md § The order a relay checks a signed call)
// against pp-specs' relay_sign_vectors.json: every registration, revoke and relay-api case, as relay a and as relay b,
// reaches the answer the file names, as the HTTPS relay does.

#include "node/relay/RelaySignedCall.h"

#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>

#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

using namespace pp::node;

namespace {

Object ReadVectors(const char* path = PP_RELAY_SIGN_VECTORS_PATH) {
  std::ifstream in(path, std::ios::binary);
  std::stringstream text;
  text << in.rdbuf();
  auto object = TryParseObject(text.str());
  EXPECT_TRUE(object.has_value()) << path;
  return object.value_or(Object{});
}

/** The op this relay checks for a vector call's domain and op. */
std::string OpOf(const Object& call) {
  const std::string domain = call.getString("domain").value_or("");
  if (domain == "pp-browser:relay-register") {
    return "register";
  }
  if (domain == "pp-browser:relay-revoke") {
    return "revoke";
  }
  if (domain != "pp-browser:relay-api") {
    return {};
  }
  static const std::map<int64_t, std::string> kOps = {
      {0, "send"},      {1, "poll_inbox"}, {2, "stream_history"}, {3, "device_register"}, {4, "device_unregister"},
      {5, "ack_inbox"}, {6, "clear_inbox"}};
  const auto it = kOps.find(call.getIf<int64_t>("op").value_or(-1));
  return it == kOps.end() ? std::string() : it->second;
}

/** The file's name for an answer (its `answers`): ok, an upgrade or audience code, bad_signature (401), malformed (400). */
std::string Verdict(const relay::SignedCallCheck& check) {
  if (check.ok()) {
    return "ok";
  }
  if (!check.refusal.code.empty()) {
    return check.refusal.code;
  }
  return check.refusal.status == 401 ? "bad_signature" : "malformed";
}

} // namespace

TEST(RelaySignedCallVectorsTest, EveryRegistrationRevokeAndRelayApiCaseGetsItsAnswer) {
  ASSERT_GE(sodium_init(), 0);
  const Object vectors = ReadVectors();
  const int64_t now = vectors.getIf<int64_t>("now_ms").value_or(0);
  const Object* relays = vectors.getObject("relays");
  const Object* account = vectors.getObject("account");
  const Array* calls = vectors.getArray("calls");
  ASSERT_TRUE(relays && account && calls);
  const std::string account_key = account->getString("public_key_b64").value_or("");
  const std::string account_id = account->getString("account_id").value_or("");
  // The account is registered at both relays; a send's sender too.
  const relay::CallerKey registered = [&](const std::string& id,
                                          const Object&) -> std::variant<std::string, relay::RelayAnswer> {
    if (id == account_id) {
      return account_key;
    }
    return relay::RelayRefusal("not_registered");
  };
  std::set<std::string> ops;
  size_t checked = 0;
  for (const auto& value : calls->elements) {
    const Object* call = asObject(value);
    ASSERT_NE(call, nullptr);
    const std::string op = OpOf(*call);
    if (op.empty()) {
      continue; // profile, heartbeat, lockers, blobs: not this relay's calls yet
    }
    const relay::SignedCallSpec* spec = relay::RelaySignedCallSpec(op);
    ASSERT_NE(spec, nullptr) << op;
    const Object* body = call->getObject("body");
    const Object* expect = call->getObject("expect");
    ASSERT_TRUE(body && expect);
    for (const char* relay_name : {"a", "b"}) {
      const Object* at = relays->getObject(relay_name);
      ASSERT_NE(at, nullptr);
      const auto check = relay::CheckSignedCall(*spec, *body, at->getString("peer_id").value_or(""), now, registered);
      EXPECT_EQ(Verdict(check), expect->getString(relay_name).value_or(""))
          << call->getString("name").value_or("") << " at relay " << relay_name << ": " << check.refusal.status << " "
          << check.refusal.body.getString("error").value_or("");
      if (check.ok() && op == "register") {
        EXPECT_EQ(check.call->account_id, account_id) << "the body's key names the account";
      }
      ++checked;
    }
    ops.insert(op);
  }
  EXPECT_EQ(ops, (std::set<std::string>{"register", "revoke", "send", "poll_inbox", "stream_history", "device_register",
                                        "device_unregister", "ack_inbox", "clear_inbox"}));
  EXPECT_GT(checked, 40u);
}

TEST(RelaySignedCallTest, TheWindowAndTheCallersRegistrationAreChecked) {
  ASSERT_GE(sodium_init(), 0);
  const Object vectors = ReadVectors();
  const int64_t now = vectors.getIf<int64_t>("now_ms").value_or(0);
  const std::string audience = vectors.getObject("relays")->getObject("a")->getString("peer_id").value_or("");
  const std::string key = vectors.getObject("account")->getString("public_key_b64").value_or("");
  const Object* poll = nullptr;
  for (const auto& value : vectors.getArray("calls")->elements) {
    if (asObject(value)->getString("name").value_or("") == "relay-api.poll_inbox") {
      poll = asObject(value)->getObject("body");
    }
  }
  ASSERT_NE(poll, nullptr);
  const auto* spec = relay::RelaySignedCallSpec("poll_inbox");
  const relay::CallerKey found = [&](const std::string&,
                                     const Object&) -> std::variant<std::string, relay::RelayAnswer> { return key; };
  EXPECT_TRUE(relay::CheckSignedCall(*spec, *poll, audience, now, found).ok());
  EXPECT_TRUE(relay::CheckSignedCall(*spec, *poll, audience, now + relay::kSignedCallWindowMs, found).ok());
  const auto late = relay::CheckSignedCall(*spec, *poll, audience, now + relay::kSignedCallWindowMs + 1, found);
  EXPECT_EQ(late.refusal.status, 401);
  EXPECT_TRUE(late.refusal.code.empty());

  const relay::CallerKey unknown = [](const std::string&,
                                      const Object&) -> std::variant<std::string, relay::RelayAnswer> {
    return relay::RelayRefusal("not_registered");
  };
  const auto refused = relay::CheckSignedCall(*spec, *poll, audience, now, unknown);
  EXPECT_EQ(refused.refusal.code, "not_registered");
  EXPECT_EQ(refused.refusal.status, 403);
  EXPECT_NE(relay::RelaySignedCallSpec("watch"), nullptr) << "watch signs a poll_inbox body";
  EXPECT_EQ(relay::RelaySignedCallSpec("profile"), nullptr);
}

// pp-specs OWNER_STATUS.md § Vector cases: the owner's two calls sign the bytes node_relay_vectors.json names.
TEST(RelaySignedCallTest, TheOwnersCallsSignTheVectorsBytes) {
  const Object vectors = ReadVectors(PP_NODE_RELAY_VECTORS_PATH);
  size_t checked = 0;
  for (const auto& [group, op] :
       {std::pair<const char*, const char*>{"owner_status", "owner-status"}, {"owner_members", "owner-members"}}) {
    const Object* calls = vectors.getObject(group);
    ASSERT_NE(calls, nullptr) << group;
    const relay::SignedCallSpec* spec = relay::RelaySignedCallSpec(op);
    ASSERT_NE(spec, nullptr) << op;
    EXPECT_EQ(spec->domain, calls->getString("domain").value_or(""));
    const Array* cases = calls->getArray("cases");
    ASSERT_NE(cases, nullptr) << group;
    for (const auto& item : cases->elements) {
      const Object& c = *std::get<ObjectPtr>(item);
      Object body;
      body.set("account_id", c.getString("account_id").value_or(""));
      if (const auto after = c.getString("after")) {
        body.set("after", *after);
      }
      body.set("sign_version", int64_t{4});
      body.set("timestamp", c.getIf<int64_t>("timestamp").value_or(0));
      const std::string audience = c.getString("audience").value_or("");
      body.set("audience", audience);
      EXPECT_EQ(BytesToHex(spec->bytes(body, audience, {})), c.getString("signed_bytes_hex").value_or(""))
          << group << " " << c.getString("name").value_or("");
      ++checked;
    }
  }
  EXPECT_EQ(checked, 3u);
}
