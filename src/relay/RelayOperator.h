#pragma once

#include "core/crypto/MlDsa.h"
#include "core/net/certificate/RelayCertificate.h"
#include "core/net/certificate/RelayOwnership.h"
#include "common/Error.h"
#include "common/Value.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include "node/Names.h"

/**
 * What an operator does for a pp-node-plus relay from the shell (projects/node-relay NR012; pp-specs
 * contracts/relay/OPERATOR_FILES.md): the node's half of certifying it (its request, installing its certificate) and,
 * for one person running their own relay, the operator's half too (a 1-of-1 set, self-certify). An operator app
 * reads and writes the same files.
 */
namespace pp::node::relay {
using namespace ::pp::core;

/** An operator key file (`kind` pp-relay-operator-key; pp-specs contracts/relay/OPERATOR_FILES.md). */
inline constexpr const char kOperatorKeyKind[] = "pp-relay-operator-key";
/** In `<profile dir>/relay/`: the installed certificate (the default of `node.relay.certificate`). */
inline constexpr const char kRelayCertificateFileName[] = "relay.cert";
/**
 * The key of the account that claimed this node (CLAIM.md), kept beside the certificate: what the owner's records signed
 * to this relay are checked with when the owner is not registered here (projects/relay-payment RP002).
 */
inline constexpr const char kRelayOwnerKeyFileName[] = "relay-owner-key.json";
/** In `<profile dir>/relay/`: the relay's signing key, a base64 32-byte seed (mode 0600), as a relay's secret is. */
inline constexpr const char kRelaySigningSeedFileName[] = "signing.seed";

/** An operator's ML-DSA-65 key, from its seed. */
struct OperatorKey {
  core::ByteVector seed;
  core::MlDsaKeyPair pair;
  core::ByteVector typed_public_key;
};

/** Reads an operator key file. */
Roe<OperatorKey> ReadOperatorKeyFile(const std::string& path);
/**
 * Writes a new operator key to `path` (mode 0600; refused when the file exists). The seed is never printed; the file
 * says to keep it offline.
 */
Roe<OperatorKey> CreateOperatorKeyFile(const std::string& path);

/** The relay's host keys: the transport key (the node's own identity) and the relay's signing key. */
struct RelayHostKeys {
  core::ByteVector transport_typed;
  core::ByteVector signing_typed;
  /** The transport key's PeerId: the audience of every signed call. */
  std::string peer_id;
};

/**
 * The relay's signing key's typed public key, from `<relay_dir>/signing.seed`, made (0600) when missing. It is a hot
 * key of the relay, never an operator's; every certificate names it, and it signs the receipts the relay issues for its
 * owner (pp-specs PROVIDER_RECEIPT.md § Who signs).
 */
Roe<core::ByteVector> LoadOrCreateRelaySigningKey(const std::string& relay_dir);
/**
 * The relay's signing key itself, from `<relay_dir>/signing.seed` (an ML-DSA-65 key from its seed, held as an operator
 * key is); none when the file is missing (it is never made here). What signs its provider's receipts and their revokes
 * (pp-specs PROVIDER_RECEIPT.md § Who signs), while its certificate certifies it.
 */
Roe<std::optional<OperatorKey>> ReadRelaySigningKey(const std::string& relay_dir);
/**
 * What signs for the relay's owner: the key in `<relay_dir>/signing.seed` when `certificate` certifies it (its
 * `signing_key`), as a raw ML-DSA-65 signer; empty when the seed is missing or the certificate names another key.
 */
Roe<core::ProviderBytesSigner> RelayReceiptSigner(const std::string& relay_dir,
                                                  const core::RelayCertificate& certificate);

/** The request card's name when none is given: "relay " and the start of the PeerId. */
std::string DefaultRequestCardName(const std::string& peer_id);
/**
 * The node's request, for whoever signs its certificate: a `.ppcard` (pp-specs contracts/sharing/CARD.md § relay-host,
 * cards SC009) named `name`, with one `relay-host` entry for `keys` and the Amp binding, signed at `now_ms` by the
 * relay's signing key `signing` (which must be `keys.signing_typed`'s). Public keys only. The file's JSON.
 */
Roe<std::string> OperatorRequestCard(const std::string& name, const RelayHostKeys& keys, const OperatorKey& signing,
                                     int64_t now_ms);

/**
 * The next certificate of a 1-of-1 relay, signed by `key`: version 2, the Amp binding, no origin, for `keys`, at
 * sequence 1, or one above `held` (which must be this key's relay: its founding set is `key` alone). `owner` (an
 * `account:…`) is named in its `owner` entry, the account that registers without an invite and signs invites; empty:
 * `held`'s owner, if it names one. Base64.
 */
Roe<std::string> SelfCertifyRelay(const OperatorKey& key, const RelayHostKeys& keys, const core::RelayCertificate* held,
                                  int64_t now_ms, const std::string& owner = {});

/** A certificate file's base64: its lines but `#` comment lines, whitespace dropped (today's `.cert` files). */
std::string CertificateBase64FromFileText(const std::string& text);
/** A certificate file: `#` lines saying what it is, then its base64. */
std::string CertificateFileText(const core::RelayCertificate& certificate);

/** What installing a certificate did. */
struct InstalledCertificate {
  std::shared_ptr<const core::RelayCertificate> certificate;
  /** It replaced one of another relay id (clients that pinned the old id must be given the new one). */
  bool new_relay_id = false;
};

/**
 * A certificate's base64 from a file a host is given: a `.ppcert` (pp-specs contracts/sharing/FILES.md, kind
 * `relay-certificate`; another kind is refused), else the text form (`#` lines, then base64) or the base64 alone.
 */
Roe<std::string> RelayCertificateBase64FromAnyFile(const std::string& text);

/** Keeps `key_b64` (typed, base64) as the key of `account_id`, the account that claims this relay (0600). */
Roe<void> KeepRelayOwnerKey(const std::string& relay_dir, const std::string& account_id, const std::string& key_b64);
/** The kept owner key when it is `owner`'s (a later claim or install by another owner leaves it unused); none else. */
std::optional<std::string> KeptRelayOwnerKey(const std::string& relay_dir, const std::string& owner);

inline constexpr const char kRelayOwnerSinceFileName[] = "relay-owner-since.json";
/**
 * Since when `owner` owns this relay, by the relay's clock (projects/node-relay NR008, membership): kept in
 * `<relay_dir>/relay-owner-since.json` and written when the owner it names is not `owner` (a claim or a certificate
 * naming another owner), as `now_ms`. With no file yet (a relay from before it, or one never owned) the owner owns it
 * since 0: its members stay. A member the relay admitted before it (Registration::registered_at_ms) was admitted under
 * another owner and needs this owner's invite to stay. A file it can't read refuses (KeptRelayOwnerSince), so the
 * relay does not start.
 */
Roe<int64_t> RelayOwnerSince(const std::string& relay_dir, const std::string& owner, int64_t now_ms);
/** What `relay-owner-since.json` says of an owner. */
struct KeptOwnerSince {
  /** The file names this owner (or there is none yet); false: it names another, an owner change. */
  bool same_owner = true;
  /** Since when, when it is the same owner (0 with no file). */
  int64_t since_ms = 0;
};
/**
 * What RelayOwnerSince keeps, read only. A file there that is not an owner record is an error naming it, never an
 * owner change: the operator repairs or deletes it.
 */
Roe<KeptOwnerSince> KeptRelayOwnerSince(const std::string& relay_dir, const std::string& owner);

/**
 * Installs the certificate in `text` (a `.ppcert`, a certificate file's text, or its base64) as `<relay_dir>/relay.cert`: read as
 * the node reads it at start (version 2, this node's `peer_id`, the Amp binding), and against the one installed: never
 * a lower sequence or another certificate at the same sequence, and another relay id only with `allow_new_relay_id`.
 * Written whole or not at all (a temporary file, then renamed).
 */
Roe<InstalledCertificate> InstallRelayCertificate(const std::string& text, const std::string& relay_dir,
                                                  const std::string& peer_id, int64_t now_ms,
                                                  bool allow_new_relay_id = false);

} // namespace pp::node::relay
