#include "relay/RelayClaim.h"

#include "node/relay/RelaySignedCall.h"
#include "relay/RelayIdentity.h"
#include "relay/RelayOperator.h"

#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/NodeClaimCode.h"
#include "core/net/RelayTransport.h"
#include "common/Utilities.h"

#include <sodium.h>

#include <algorithm>
#include <cstdio>
#include <string_view>

#include <utility>

namespace pp::node::relay {

namespace {

std::string Text(const Object& body, const char* key) {
  return body.getString(key).value_or("");
}

} // namespace

RelayClaim::RelayClaim(Clock clock) : clock_(std::move(clock)) {}

int64_t RelayClaim::Now() const {
  return clock_ ? clock_() : util::NowUnixMs();
}

std::string RelayClaim::Secret() {
  const std::lock_guard<std::mutex> lock(mu_);
  if (claimed_) {
    return {};
  }
  const int64_t now = Now();
  if (secret_.empty() || now >= secret_ends_) {
    secret_ = core::NewNodeClaimSecret();
    secret_ends_ = now + kClaimSecretLifeMs;
  }
  return secret_;
}

int64_t RelayClaim::SecretEnds() const {
  const std::lock_guard<std::mutex> lock(mu_);
  return secret_.empty() ? 0 : secret_ends_;
}

bool RelayClaim::SecretMatches(const std::string& secret) const {
  const std::lock_guard<std::mutex> lock(mu_);
  if (claimed_ || secret_.empty() || Now() >= secret_ends_ || secret.size() != secret_.size()) {
    return false;
  }
  return sodium_memcmp(secret.data(), secret_.data(), secret_.size()) == 0;
}

bool RelayClaim::AllowCall() {
  const std::lock_guard<std::mutex> lock(mu_);
  const int64_t now = Now();
  while (!calls_.empty() && now - calls_.front() >= 60 * 1000) {
    calls_.pop_front();
  }
  if (calls_.size() >= kClaimCallsPerMinute) {
    return false;
  }
  calls_.push_back(now);
  return true;
}

bool RelayClaim::Claimed() const {
  const std::lock_guard<std::mutex> lock(mu_);
  return claimed_;
}

std::shared_ptr<const core::RelayCertificate> RelayClaim::Certificate() const {
  const std::lock_guard<std::mutex> lock(mu_);
  return certificate_;
}

void RelayClaim::Took(std::shared_ptr<const core::RelayCertificate> certificate) {
  const std::lock_guard<std::mutex> lock(mu_);
  certificate_ = std::move(certificate);
  claimed_ = true;
  taken_ = true;
  secret_.clear(); // spent
  secret_ends_ = 0;
}

bool RelayClaim::TakeClaimed() {
  const std::lock_guard<std::mutex> lock(mu_);
  return std::exchange(taken_, false);
}

std::optional<std::string> RelayClaimCode(RelayClaim& claim, const std::string& peer_id,
                                          const std::vector<std::string>& addrs, const std::vector<std::string>& relays,
                                          core::RelayLinkForm form) {
  std::string secret = claim.Secret();
  if (secret.empty()) {
    return std::nullopt;
  }
  core::NodeClaimCode code{.peer_id = peer_id,
                           .secret = std::move(secret),
                           .addrs = core::RelayDialHints(peer_id, addrs),
                           .relays = core::RelayLinkRelays(peer_id, relays)};
  auto text = core::EncodeNodeClaimCode(code, form);
  if (!text) {
    return std::nullopt;
  }
  return std::move(*text);
}

namespace {

/** `/ip4/<a.b.c.d>/…` in 10/8, 172.16/12 or 192.168/16. */
bool IsPrivateIpv4Multiaddr(const std::string& addr) {
  constexpr std::string_view kIp4 = "/ip4/";
  if (addr.rfind(kIp4, 0) != 0) {
    return false;
  }
  const size_t end = addr.find('/', kIp4.size());
  const std::string ip = addr.substr(kIp4.size(), end == std::string::npos ? std::string::npos : end - kIp4.size());
  unsigned a = 0, b = 0, c = 0, d = 0;
  char tail = 0;
  if (std::sscanf(ip.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4 || a > 255 || b > 255 || c > 255 ||
      d > 255) {
    return false;
  }
  return a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168);
}

void AppendOnce(std::vector<std::string>& out, const std::string& addr) {
  if (std::find(out.begin(), out.end(), addr) == out.end()) {
    out.push_back(addr);
  }
}

} // namespace

std::vector<std::string> ClaimCodeAddresses(const std::vector<std::string>& listen,
                                            const std::vector<std::string>& advertised,
                                            const std::vector<std::string>& hints) {
  std::vector<std::string> out;
  for (const auto& addr : listen) {
    if (IsPrivateIpv4Multiaddr(addr)) {
      AppendOnce(out, addr);
    }
  }
  for (const auto& addr : advertised) {
    AppendOnce(out, addr);
  }
  for (const auto& addr : hints) {
    AppendOnce(out, addr);
  }
  for (const auto& addr : listen) {
    AppendOnce(out, addr);
  }
  return out;
}

std::vector<std::string> ClaimLinkAddresses(const std::vector<std::string>& listen,
                                            const std::vector<std::string>& advertised,
                                            const std::vector<std::string>& hints) {
  std::vector<std::string> out;
  for (const auto& addr : advertised) {
    AppendOnce(out, addr);
  }
  for (const auto& addr : hints) {
    AppendOnce(out, addr);
  }
  for (const auto& addr : listen) {
    if (IsPrivateIpv4Multiaddr(addr)) {
      AppendOnce(out, addr);
    }
  }
  return out;
}

void AddClaimCalls(RelayCallRouter& calls, std::shared_ptr<RelayClaim> claim, RelayClaimContext context) {
  auto ctx = std::make_shared<const RelayClaimContext>(std::move(context));
  const auto now = [ctx]() { return ctx->clock ? ctx->clock() : util::NowUnixMs(); };
  // Claimed, not yet restarted as the claimed relay: the old services (no certificate, no owner) don't answer for it.
  calls.SetGate([claim](const std::string& op) -> std::optional<RelayAnswer> {
    if (!claim->Claimed() || op == "relay_identity" || op == core::relay_op::kClaim ||
        op == core::relay_op::kClaimRequest) {
      return std::nullopt;
    }
    RelayAnswer answer = RelayRefusal("busy", "claimed: starting as the claimed relay; again in a moment");
    answer.body.set("retry_after_s", int64_t{1});
    return answer;
  });
  // One claim at a time from the check to the spend: two calls with the live secret cannot both install.
  auto claiming = std::make_shared<std::mutex>();

  // `claim_request` (unsigned): the request card `pp-node operator request` writes.
  calls.Add(std::string(core::relay_op::kClaimRequest), [claim, ctx, now](const std::string&, const Object&) {
    if (claim->Claimed()) {
      return RelayRefusal("already_claimed", "this node has an owner");
    }
    if (!claim->AllowCall()) {
      return RelayRefusal("busy", "too many claim calls: again in a minute");
    }
    auto signing = LoadOrCreateRelaySigningKey(ctx->work_dir);
    auto key = ReadRelaySigningKey(ctx->work_dir);
    if (!signing || !key || !*key) {
      return RelayError(500, "the relay's signing key cannot be read");
    }
    auto card = OperatorRequestCard(DefaultRequestCardName(ctx->peer_id),
                                    RelayHostKeys{ctx->transport_typed, *signing, ctx->peer_id}, **key, now());
    if (!card) {
      return RelayError(500, card.error().message);
    }
    RelayAnswer answer;
    answer.body.set("card_b64", core::Base64Encode(core::ByteVector(card->begin(), card->end())));
    return answer;
  });

  // `claim` (signed): PROTOCOL.md's order, then CLAIM.md's: unclaimed, the secret, the certificate, the owner.
  calls.Add(std::string(core::relay_op::kClaim), [claim, ctx, now, claiming](const std::string&, const Object& body) {
    if (!claim->AllowCall()) {
      return RelayRefusal("busy", "too many claim calls: again in a minute");
    }
    const int64_t at = now();
    // The caller's key is the body's own; its hash must be the account it names.
    const CallerKey own_key = [](const std::string& account_id,
                                 const Object& call) -> std::variant<std::string, RelayAnswer> {
      const std::string key_b64 = Text(call, "public_key_b64");
      const core::TypedRead key = core::ReadTypedBlobB64(crypto::BlobKind::kSignaturePublicKey, key_b64, "account key");
      if (!key.ok()) {
        return RelayError(400, "public_key_b64 is malformed");
      }
      auto named = core::AccountIdFromMlDsaPublicKey(key.raw);
      if (!named || *named != account_id) {
        return RelayError(400, "public_key_b64 is not account_id's key");
      }
      return key_b64;
    };
    const auto check = CheckSignedCall(*RelaySignedCallSpec(core::relay_op::kClaim), body, ctx->peer_id, at, own_key);
    if (!check.ok()) {
      return check.refusal;
    }
    const std::lock_guard<std::mutex> one_at_a_time(*claiming);
    if (claim->Claimed()) {
      return RelayRefusal("already_claimed", "this node has an owner");
    }
    if (!claim->SecretMatches(Text(body, "secret"))) {
      return RelayRefusal("invalid_claim_secret", "the claim code is old or wrong: read the one the node shows now");
    }
    auto certificate = ReadRelayCertificateText(Text(body, "certificate_b64"), ctx->peer_id, at, "the certificate");
    if (!certificate) {
      return RelayRefusal("invalid_claim_certificate", certificate.error().message);
    }
    auto signing = LoadOrCreateRelaySigningKey(ctx->work_dir);
    if (!signing) {
      return RelayError(500, "the relay's signing key cannot be read");
    }
    if ((*certificate)->body.signing_key != *signing) {
      return RelayRefusal("invalid_claim_certificate", "the certificate names another signing key than this relay's");
    }
    if (RelayCertificateOwner(**certificate) != check.call->account_id) {
      return RelayRefusal("invalid_claim_certificate", "the certificate's owner is not account_id");
    }
    // The owner's key first, so a relay serving the certificate always has it: what the owner signs to this relay (its
    // offers) is checked with it (projects/relay-payment RP002). A key kept for a claim that then fails is unused.
    if (auto kept = KeepRelayOwnerKey(ctx->work_dir, check.call->account_id, Text(body, "public_key_b64")); !kept) {
      return RelayError(500, kept.error().message);
    }
    auto installed = InstallRelayCertificate(Text(body, "certificate_b64"), ctx->work_dir, ctx->peer_id, at);
    if (!installed) {
      return RelayError(500, installed.error().message);
    }
    claim->Took(installed->certificate);
    const core::NodeRelayLink link{
        .peer_id = ctx->peer_id,
        .relay_id = installed->certificate->relay_id,
        .addrs = core::RelayDialHints(ctx->peer_id, ctx->addrs ? ctx->addrs() : std::vector<std::string>{}),
        .relays = core::RelayLinkRelays(ctx->peer_id, ctx->relays ? ctx->relays() : std::vector<std::string>{})};
    RelayAnswer answer;
    answer.body.set("relay_id", installed->certificate->relay_id.ToString());
    if (auto text = core::EncodeRelayLink(link)) {
      answer.body.set("link", *text);
    }
    return answer;
  });
}

} // namespace pp::node::relay
