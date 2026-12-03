#pragma once

#include "node/relay/RelayCalls.h"
#include "core/net/certificate/RelayCertificate.h"
#include "common/Error.h"

#include <cstdint>
#include <memory>
#include <string>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/**
 * The relay's certificate from its file (`node.relay.certificate`): standard base64 of a certificate its operator set
 * signed, read as a relay reads (version 2, CERTIFICATE_V2.md). Refused unless it is accepted, certifies this node's
 * transport key (its PeerId is `local_peer_id`: the audience every signed call names, and the one the Amp session
 * proves) and declares the Amp binding. Each refusal says why, so the node does not start a relay that cannot prove
 * who it is.
 */
Roe<std::shared_ptr<const core::RelayCertificate>> LoadRelayCertificate(const std::string& path,
                                                                        const std::string& local_peer_id,
                                                                        int64_t now_ms);

/** The same checks on a certificate file's text (its `#` lines skipped) or its base64; `what` names it in errors. */
Roe<std::shared_ptr<const core::RelayCertificate>> ReadRelayCertificateText(const std::string& text,
                                                                            const std::string& local_peer_id,
                                                                            int64_t now_ms, const std::string& what);

/**
 * `relay_identity` (PROTOCOL.md § Unsigned calls): `{schema_version: 2, relay_id, certificate_b64}`; with no
 * certificate, `relay_identity_unavailable`.
 */
RelayAnswer RelayIdentityAnswer(const core::RelayCertificate* certificate);

} // namespace pp::node::relay
