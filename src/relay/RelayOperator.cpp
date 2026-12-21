#include "relay/RelayOperator.h"

#include "relay/RelayIdentity.h"

#include "common/ValueJson.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "core/people/card/Card.h"
#include "core/people/card/SharedFile.h"

#include <sodium.h>

#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <system_error>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

namespace fs = std::filesystem;

Roe<std::string> ReadText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return Error("cannot read " + path);
  }
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

/** Writes `text` to `path` whole or not at all (a temporary file beside it, then renamed), with `perms`. */
Roe<void> WriteWhole(const std::string& path, const std::string& text, const fs::perms perms) {
  const fs::path target(path);
  std::error_code ec;
  if (target.has_parent_path()) {
    fs::create_directories(target.parent_path(), ec);
  }
  const fs::path temporary = target.string() + ".tmp";
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) {
      return Error("cannot write " + temporary.string());
    }
    out << text;
    if (!out.flush()) {
      return Error("cannot write " + temporary.string());
    }
  }
  fs::permissions(temporary, perms, fs::perm_options::replace, ec);
  if (ec) {
    return Error("cannot set the permissions of " + temporary.string() + ": " + ec.message());
  }
  fs::rename(temporary, target, ec);
  if (ec) {
    return Error("cannot move " + temporary.string() + " to " + path + ": " + ec.message());
  }
  return {};
}

// POSIX modes. Windows' std::filesystem models only read-only or not, so there a file is as private as the folder it
// is in (the profile folder's ACL, the user's own); the tests check the modes on POSIX only.
constexpr fs::perms kPrivate = fs::perms::owner_read | fs::perms::owner_write;
constexpr fs::perms kPublic = kPrivate | fs::perms::group_read | fs::perms::others_read;

/** The relay role's folder, made private (0700) when this makes it. */
Roe<void> EnsureRelayDir(const std::string& relay_dir) {
  std::error_code ec;
  if (fs::exists(relay_dir, ec)) {
    return {};
  }
  fs::create_directories(relay_dir, ec);
  if (ec) {
    return Error("cannot create " + relay_dir + ": " + ec.message());
  }
  fs::permissions(relay_dir, fs::perms::owner_all, fs::perm_options::replace, ec);
  return {};
}

Roe<OperatorKey> KeyFromSeed(core::ByteVector seed) {
  if (seed.size() != crypto::kMlDsa65SeedBytes) {
    return Error("an operator key's seed is 32 bytes");
  }
  auto pair = MlDsa::GenerateKeyPairFromSeed(seed);
  if (!pair) {
    return pair.error();
  }
  auto typed = TypedSigningPublicKey(pair->public_key);
  if (!typed) {
    return typed.error();
  }
  return OperatorKey{.seed = std::move(seed), .pair = std::move(*pair), .typed_public_key = std::move(*typed)};
}

core::ByteVector FreshSeed() {
  core::ByteVector seed(crypto::kMlDsa65SeedBytes);
  randombytes_buf(seed.data(), seed.size());
  return seed;
}

} // namespace

Roe<OperatorKey> ReadOperatorKeyFile(const std::string& path) {
  auto text = ReadText(path);
  if (!text) {
    return Error("operator key: " + text.error().message);
  }
  const auto file = TryParseObject(*text);
  if (!file || file->getString("kind").value_or("") != kOperatorKeyKind) {
    return Error("operator key: " + path + " is not a " + kOperatorKeyKind + " file");
  }
  if (file->getIf<int64_t>("version").value_or(0) != 1) {
    return Error("operator key: " + path + " is a version this build does not read");
  }
  auto seed = Base64Decode(file->getString("seed_b64").value_or(""));
  if (!seed) {
    return Error("operator key: " + path + " has no seed");
  }
  auto key = KeyFromSeed(std::move(*seed));
  if (!key) {
    return Error("operator key: " + path + ": " + key.error().message);
  }
  if (const auto listed = file->getString("public_key_b64"); listed && *listed != Base64Encode(key->typed_public_key)) {
    return Error("operator key: " + path + "'s public key is not its seed's");
  }
  return key;
}

Roe<OperatorKey> CreateOperatorKeyFile(const std::string& path) {
  std::error_code ec;
  if (fs::exists(path, ec)) {
    return Error("operator key: " + path + " exists (read it, or choose another path)");
  }
  auto key = KeyFromSeed(FreshSeed());
  if (!key) {
    return key.error();
  }
  Object file;
  file.set("kind", kOperatorKeyKind);
  file.set("version", int64_t{1});
  file.set("note", "A relay operator key: keep this file offline and private. Its seed signs relay certificates.");
  file.set("seed_b64", Base64Encode(key->seed));
  file.set("public_key_b64", Base64Encode(key->typed_public_key));
  if (auto written = WriteWhole(path, DumpJson(file, 2) + "\n", kPrivate); !written) {
    return Error("operator key: " + written.error().message);
  }
  return key;
}

namespace {

/** `<relay_dir>/signing.seed`'s key: none when the file is missing. */
Roe<std::optional<OperatorKey>> ReadSigningSeed(const std::string& path) {
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    return std::optional<OperatorKey>{};
  }
  auto text = ReadText(path);
  if (!text) {
    return Error("relay signing key: " + text.error().message);
  }
  std::string b64;
  for (const char c : *text) {
    if (!std::isspace(static_cast<unsigned char>(c))) {
      b64 += c;
    }
  }
  auto decoded = Base64Decode(b64);
  if (!decoded) {
    return Error("relay signing key: " + path + " is not a base64 seed");
  }
  auto key = KeyFromSeed(std::move(*decoded));
  if (!key) {
    return Error("relay signing key: " + path + ": " + key.error().message);
  }
  return std::optional<OperatorKey>{std::move(*key)};
}

} // namespace

Roe<core::ByteVector> LoadOrCreateRelaySigningKey(const std::string& relay_dir) {
  if (auto made = EnsureRelayDir(relay_dir); !made) {
    return Error("relay signing key: " + made.error().message);
  }
  const std::string path = (fs::path(relay_dir) / kRelaySigningSeedFileName).string();
  auto held = ReadSigningSeed(path);
  if (!held) {
    return held.error();
  }
  if (*held) {
    return (*held)->typed_public_key;
  }
  auto key = KeyFromSeed(FreshSeed());
  if (!key) {
    return Error("relay signing key: " + key.error().message);
  }
  if (auto written = WriteWhole(path, Base64Encode(key->seed) + "\n", kPrivate); !written) {
    return Error("relay signing key: " + written.error().message);
  }
  return key->typed_public_key;
}

Roe<std::optional<OperatorKey>> ReadRelaySigningKey(const std::string& relay_dir) {
  return ReadSigningSeed((fs::path(relay_dir) / kRelaySigningSeedFileName).string());
}

Roe<core::ProviderBytesSigner> RelayReceiptSigner(const std::string& relay_dir,
                                                  const core::RelayCertificate& certificate) {
  auto key = ReadRelaySigningKey(relay_dir);
  if (!key) {
    return key.error();
  }
  if (!*key || (*key)->typed_public_key != certificate.body.signing_key) {
    return core::ProviderBytesSigner{};
  }
  return core::ProviderBytesSigner(
      [secret = (*key)->pair.secret_key](const core::ByteVector& bytes) -> Roe<std::string> {
        auto signature = MlDsa::Sign(secret, bytes);
        if (!signature) {
          return signature.error();
        }
        return Base64Encode(*signature);
      });
}

std::string DefaultRequestCardName(const std::string& peer_id) {
  return "relay " + peer_id.substr(0, 12);
}

Roe<std::string> OperatorRequestCard(const std::string& name, const RelayHostKeys& keys, const OperatorKey& signing,
                                     const int64_t now_ms) {
  if (signing.typed_public_key != keys.signing_typed) {
    return Error("the request is signed by the relay's own signing key, not another");
  }
  CardRelayHost host;
  host.peer_id = keys.peer_id;
  host.transport_key = keys.transport_typed;
  host.signing_key = keys.signing_typed;
  host.bindings = {"amp"};
  host.issued_at = now_ms;
  auto signed_host = SignCardRelayHost(name, std::move(host), [&signing](const ByteVector& bytes) {
    return MlDsa::Sign(signing.pair.secret_key, bytes);
  });
  if (!signed_host) {
    return signed_host.error();
  }
  Card card;
  card.name = name;
  card.entries.emplace_back(std::move(*signed_host));
  return CardFileJson(card);
}

Roe<std::string> SelfCertifyRelay(const OperatorKey& key, const RelayHostKeys& keys, const core::RelayCertificate* held,
                                  const int64_t now_ms, const std::string& owner) {
  auto set = MakeOperatorSet(1, {key.typed_public_key});
  if (!set) {
    return set.error();
  }
  if (held && held->relay_id != set->Id()) {
    return Error("the certificate installed is of relay " + held->relay_id.ToString() +
                 ", not of this operator key's (" + set->Id().ToString() + ")");
  }
  RelayCertificateBody body;
  body.version = kRelayCertificateVersion2;
  body.founding = std::move(*set);
  body.sequence = held ? held->body.sequence + 1 : 1;
  body.issued_at = now_ms;
  body.transport_key = keys.transport_typed;
  body.signing_key = keys.signing_typed;
  body.bindings = kRelayBindingAmp;
  const std::string named = !owner.empty() ? owner : (held ? RelayCertificateOwner(*held).value_or("") : std::string());
  if (!named.empty()) {
    if (named.rfind("account:", 0) != 0) {
      return Error("the owner is an Account ID (account:…), not " + named);
    }
    auto ext = WithRelayOwner({}, named);
    if (!ext) {
      return ext.error();
    }
    body.ext = std::move(ext.value());
  }
  auto blob = SignRelayCertificate(body, {OperatorSigner{.signer_index = 0, .secret_key = key.pair.secret_key}});
  if (!blob) {
    return blob.error();
  }
  return Base64Encode(*blob);
}

std::string CertificateBase64FromFileText(const std::string& text) {
  std::istringstream lines(text);
  std::string line;
  std::string b64;
  while (std::getline(lines, line)) {
    size_t first = 0;
    while (first < line.size() && std::isspace(static_cast<unsigned char>(line[first]))) {
      ++first;
    }
    if (first < line.size() && line[first] == '#') {
      continue;
    }
    for (const char c : line) {
      if (!std::isspace(static_cast<unsigned char>(c))) {
        b64 += c;
      }
    }
  }
  return b64;
}

Roe<std::string> RelayCertificateBase64FromAnyFile(const std::string& text) {
  const size_t first = text.find_first_not_of(" \t\r\n");
  if (first == std::string::npos || text[first] != '{') {
    return CertificateBase64FromFileText(text);
  }
  auto file = ReadCertificateFile(text);
  if (!file) {
    return file.error();
  }
  if (file->kind != kCertificateKindRelay) {
    return Error("a " + file->kind + " file, not a relay certificate");
  }
  return Base64Encode(file->certificate);
}

std::string CertificateFileText(const core::RelayCertificate& certificate) {
  std::string text;
  text += "# A pp-node-plus relay's certificate " + std::to_string(certificate.body.sequence) + " (version " +
          std::to_string(certificate.body.version) + ", the Amp binding), for relay id\n";
  text += "#   " + certificate.relay_id.ToString() + "\n";
  text += "# certifying the node " + certificate.audience_peer_id + ".\n";
  text += "# Public: a certificate, not a key (pp-specs contracts/relay/OPERATOR_FILES.md).\n";
  text += certificate.ToBase64() + "\n";
  return text;
}

Roe<void> KeepRelayOwnerKey(const std::string& relay_dir, const std::string& account_id, const std::string& key_b64) {
  if (auto made = EnsureRelayDir(relay_dir); !made) {
    return made;
  }
  Object file;
  file.set("account_id", account_id);
  file.set("public_key_b64", key_b64);
  return WriteWhole((fs::path(relay_dir) / kRelayOwnerKeyFileName).string(), DumpJson(file, 2) + "\n", kPrivate);
}

std::optional<std::string> KeptRelayOwnerKey(const std::string& relay_dir, const std::string& owner) {
  const auto text = ReadText((fs::path(relay_dir) / kRelayOwnerKeyFileName).string());
  if (!text) {
    return std::nullopt;
  }
  const auto file = TryParseObject(*text);
  const std::string key = file ? file->getString("public_key_b64").value_or("") : std::string();
  if (!file || file->getString("account_id").value_or("") != owner || key.empty()) {
    return std::nullopt;
  }
  return key;
}

Roe<KeptOwnerSince> KeptRelayOwnerSince(const std::string& relay_dir, const std::string& owner) {
  const std::string path = (fs::path(relay_dir) / kRelayOwnerSinceFileName).string();
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    return KeptOwnerSince{};
  }
  // A file that can't be read is not an owner change: the relay refuses to start rather than revoke every member.
  const auto unreadable = [&path](const std::string& why) {
    return Error(path + " " + why + ": repair it, or delete it to count every registration as admitted under the " +
                 "current owner");
  };
  const auto text = ReadText(path);
  if (!text) {
    return unreadable("can't be read (" + text.error().message + ")");
  }
  const auto file = TryParseObject(*text);
  const std::string account = file ? file->getString("account_id").value_or("") : std::string();
  const int64_t since = file ? file->getIf<int64_t>("since_ms").value_or(-1) : -1;
  if (account.empty() || since < 0) {
    return unreadable("is not an owner record ({\"account_id\", \"since_ms\"})");
  }
  return KeptOwnerSince{.same_owner = account == owner, .since_ms = account == owner ? since : 0};
}

Roe<int64_t> RelayOwnerSince(const std::string& relay_dir, const std::string& owner, const int64_t now_ms) {
  auto kept = KeptRelayOwnerSince(relay_dir, owner);
  if (!kept) {
    return kept.error();
  }
  const std::string path = (fs::path(relay_dir) / kRelayOwnerSinceFileName).string();
  std::error_code ec;
  if (kept->same_owner && fs::exists(path, ec)) {
    return kept->since_ms;
  }
  const int64_t since = kept->same_owner ? 0 : now_ms; // no file: the owner from before it keeps its members
  if (auto made = EnsureRelayDir(relay_dir); !made) {
    return made.error();
  }
  Object file;
  file.set("account_id", owner);
  file.set("since_ms", since);
  if (auto written = WriteWhole(path, DumpJson(file, 2) + "\n", kPrivate); !written) {
    return written.error();
  }
  return since;
}

Roe<InstalledCertificate> InstallRelayCertificate(const std::string& text, const std::string& relay_dir,
                                                  const std::string& peer_id, const int64_t now_ms,
                                                  const bool allow_new_relay_id) {
  if (auto made = EnsureRelayDir(relay_dir); !made) {
    return made.error();
  }
  const std::string path = (fs::path(relay_dir) / kRelayCertificateFileName).string();
  auto b64 = RelayCertificateBase64FromAnyFile(text);
  if (!b64) {
    return Error("the certificate offered: " + b64.error().message);
  }
  auto offered = ReadRelayCertificateText(*b64, peer_id, now_ms, "the certificate offered");
  if (!offered) {
    return offered.error();
  }
  InstalledCertificate installed{.certificate = std::move(*offered)};
  std::error_code ec;
  if (fs::exists(path, ec)) {
    if (auto held = LoadRelayCertificate(path, peer_id, now_ms)) {
      if ((*held)->relay_id != installed.certificate->relay_id) {
        if (!allow_new_relay_id) {
          return Error("the certificate installed is of relay " + (*held)->relay_id.ToString() + ", this one of " +
                       installed.certificate->relay_id.ToString() +
                       ": clients that pinned the old id would refuse the new one (--new-relay-id replaces it)");
        }
        installed.new_relay_id = true;
      } else {
        switch (CompareRelayCertificates(held->get(), *installed.certificate)) {
          case RelayCertificateOffer::Adopted:
            break;
          case RelayCertificateOffer::Same:
            return installed; // nothing to change
          case RelayCertificateOffer::Lower:
            return Error("the certificate installed is at sequence " + std::to_string((*held)->body.sequence) +
                         ", this one at " + std::to_string(installed.certificate->body.sequence) + ": never lower");
          case RelayCertificateOffer::Conflict:
            return Error("another certificate is installed at sequence " + std::to_string((*held)->body.sequence) +
                         ": operators never sign two");
        }
      }
    }
  }
  if (auto written = WriteWhole(path, CertificateFileText(*installed.certificate), kPublic); !written) {
    return written.error();
  }
  return installed;
}

} // namespace pp::node::relay
