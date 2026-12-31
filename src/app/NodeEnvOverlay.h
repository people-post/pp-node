#pragma once

#include "app/NodeConfig.h"

#include "common/Error.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pp::node {

/** Split comma-separated bootstrap multiaddrs; empty tokens dropped. */
std::vector<std::string> ParsePpNodeBootstrapPeersCsv(std::string_view csv);

/**
 * Apply PP_NODE_* deploy overlays onto loaded config (file/defaults).
 * Full precedence: CLI → env → config file → defaults.
 *
 * Env keys:
 *   PP_NODE_DATA_DIR
 *   PP_NODE_BOOTSTRAP_PEERS   (comma-separated multiaddrs)
 *   PP_NODE_CAP_CIRCUIT_RELAY
 *   PP_NODE_CAP_MEDIA_RELAY
 *   PP_NODE_CAP_DHT
 *   PP_NODE_CAPACITY_RESERVATIONS / _BRIDGES / _GROUP_CALLS   (mesh.capacity; a positive count)
 *   PP_NODE_LIMITS_MAX_LINKS / _MAX_PENDING_INBOUND   (mesh.limits; a positive count)
 *   PP_NODE_LIMITS_PER_SOURCE / _MAX_SOURCES / _PER_ASSOCIATION / _OPENS   (mesh.limits; a count, 0 = that budget off)
 *   PP_NODE_LIMITS_MIN_REKEY_INTERVAL_MS / _TURN_BUDGET_US / _UNANSWERED_SEND_WINDOW_MS   (mesh.limits; 0 = off)
 *   PP_NODE_CAPACITY_LINKS   (deprecated: read as PP_NODE_LIMITS_MAX_LINKS, with a warning, unless that is set)
 *   PP_NODE_ADVERTISE_MULTIADDRS
 *   PP_NODE_MESH_PUBLISH
 *   PP_NODE_REGISTRATION_BASE_URL  (clears registration.relay_id: another relay's)
 *   PP_NODE_REGISTRATION_RELAY_ID  (registration.relay_id: the relay id that relay proves, `relay:…`)
 *   PP_NODE_RELAY_CONTENT_SHA256   (relay.content_sha256: send x-amz-content-sha256 on relay POST/PUT)
 *   (PP_NODE_IDENTITY_SEED and PP_NODE_AMP_UDP_PORT are applied in NodeBootstrap, not here)
 * NodeBootstrap then defaults the registration relay's id (DefaultNodeRegistrationRelayId).
 */
void ApplyPpNodeConfigEnvOverlays(NodeConfig& config);

/**
 * PP_NODE_AMP_UDP_PORT's value (`value`, nullptr when unset or empty): nothing when unset, else the port, a whole
 * number 0–65535 with spaces around ignored (0: one the system picks). Anything else is an error naming the setting:
 * the node does not start, as with a `mesh.amp_udp_port` past 65535 in the config file.
 */
Roe<std::optional<int>> ReadAmpUdpPortEnv(const char* value);

/**
 * The relay the node registers at is expected to prove `registration.relay_id` (a relay's address is its origin and its relay id); empty
 * while it is the compiled prod registration URL (`compiled_prod_relay`, the compiled origin + /api/relay): the
 * compiled prod relay's id (`pending` while its operator set is not made: the node does not register). Another URL
 * without one keeps none (a developer build pins that relay's first valid certificate, with a warning).
 */
void DefaultNodeRegistrationRelayId(ServiceEndpointConfig& registration, const std::string& compiled_prod_relay,
                                    const std::string& compiled_prod_relay_id);

/** A relay base URL as the node compares it: trimmed, no trailing `/`, scheme and host lower case, no default port. */
std::string NodeRelayUrlKey(const std::string& url);

/**
 * Why the node may not register at `registration` ): a registration URL whose `relay_id` (after
 * DefaultNodeRegistrationRelayId) is the build's placeholder or not a relay id (any build), or is empty outside a
 * developer build — the message names the setting; "" when it may (or there is no registration URL). A developer
 * build pins that relay on its first valid certificate instead, warned.
 */
std::string NodeRegistrationIdProblem(const ServiceEndpointConfig& registration, bool developer_build);

} // namespace pp::node
