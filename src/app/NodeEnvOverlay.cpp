#include "app/NodeEnvOverlay.h"

#include "core/crypto/RelayId.h"
#include "core/product/DeploymentProfile.h"
#include "common/Logger.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>

namespace pp::node {
using namespace ::pp::core;
namespace {

const char* EnvOrNull(const char* name) {
  const char* v = std::getenv(name);
  if (v == nullptr || v[0] == '\0') {
    return nullptr;
  }
  return v;
}

/** A positive count from `name` into `out` (mesh.capacity); anything else leaves it. */
void ApplyCapacityEnv(const char* name, size_t& out) {
  const char* value = EnvOrNull(name);
  if (value == nullptr) {
    return;
  }
  try {
    const long long parsed = std::stoll(value);
    if (parsed > 0) {
      out = static_cast<size_t>(parsed);
    }
  } catch (...) {
  }
}

/** What a limit may be (as pp-cpp-core reads `mesh.limits`): positive, or zero too where 0 turns it off. */
enum class LimitRange { Positive, NonNegative };

/** `value` as a whole number in [0 or 1, max]; nothing otherwise (not a number, trailing text, negative, too big). */
std::optional<int64_t> ParseLimit(const char* value, const LimitRange range, const int64_t max) {
  try {
    size_t used = 0;
    const long long parsed = std::stoll(value, &used);
    const int64_t min = range == LimitRange::Positive ? 1 : 0;
    if (used != std::string(value).size() || parsed < min || parsed > max) {
      return std::nullopt;
    }
    return static_cast<int64_t>(parsed);
  } catch (...) {
    return std::nullopt;
  }
}

/** A count from `name` into `out` (mesh.limits); a bad value keeps the config's, with a warning. */
template <typename Count>
void ApplyLimitCountEnv(const char* name, const LimitRange range, std::optional<Count>& out) {
  const char* value = EnvOrNull(name);
  if (value == nullptr) {
    return;
  }
  const auto max = static_cast<int64_t>(std::min<uint64_t>(std::numeric_limits<Count>::max(),
                                                           static_cast<uint64_t>(std::numeric_limits<int64_t>::max())));
  if (const auto parsed = ParseLimit(value, range, max)) {
    out = static_cast<Count>(*parsed);
  } else {
    logging::getLogger("Config").warning << name << "=" << value << " is not a "
                                         << (range == LimitRange::Positive ? "positive" : "non-negative")
                                         << " whole number: ignored";
  }
}

/** A duration in `Duration`'s unit from `name` into `out` (mesh.limits); a bad value keeps the config's, warned. */
template <typename Duration>
void ApplyLimitDurationEnv(const char* name, std::optional<Duration>& out) {
  const char* value = EnvOrNull(name);
  if (value == nullptr) {
    return;
  }
  if (const auto parsed = ParseLimit(value, LimitRange::NonNegative, std::numeric_limits<int64_t>::max())) {
    out = Duration(*parsed);
  } else {
    logging::getLogger("Config").warning << name << "=" << value << " is not a non-negative whole number: ignored";
  }
}

/**
 * `mesh.limits` (pp-cpp-core v4, pp-cpp-mesh-types MeshLimits): the overrides of the serving node's preset an
 * operator tunes, named as the config's keys. The link table is positive; an Amp budget, the rekey interval, the
 * turn budget and the unanswered-send window may be 0 (off). The live paths' timers are a call's, not a node's: config
 * only.
 */
void ApplyLimitsEnv(mesh::MeshLimits& limits) {
  ApplyLimitCountEnv("PP_NODE_LIMITS_MAX_LINKS", LimitRange::Positive, limits.max_links);
  ApplyLimitCountEnv("PP_NODE_LIMITS_MAX_PENDING_INBOUND", LimitRange::Positive, limits.max_pending_inbound);
  ApplyLimitCountEnv("PP_NODE_LIMITS_PER_SOURCE", LimitRange::NonNegative, limits.per_source);
  ApplyLimitCountEnv("PP_NODE_LIMITS_MAX_SOURCES", LimitRange::NonNegative, limits.max_sources);
  ApplyLimitCountEnv("PP_NODE_LIMITS_PER_ASSOCIATION", LimitRange::NonNegative, limits.per_association);
  ApplyLimitCountEnv("PP_NODE_LIMITS_OPENS", LimitRange::NonNegative, limits.opens);
  ApplyLimitDurationEnv("PP_NODE_LIMITS_MIN_REKEY_INTERVAL_MS", limits.min_rekey_interval);
  ApplyLimitDurationEnv("PP_NODE_LIMITS_TURN_BUDGET_US", limits.turn_budget);
  // pp-cpp-mesh-types v2.4: a link whose sends go unanswered this long is probed, and let go if that goes unanswered.
  ApplyLimitDurationEnv("PP_NODE_LIMITS_UNANSWERED_SEND_WINDOW_MS", limits.unanswered_send_window);
  // Deployed nodes (before pp-cpp-core v4): the link table was PP_NODE_CAPACITY_LINKS. Read into max_links, warned,
  // unless the new name is set.
  if (const char* old_links = EnvOrNull("PP_NODE_CAPACITY_LINKS")) {
    auto log = logging::getLogger("Config");
    if (EnvOrNull("PP_NODE_LIMITS_MAX_LINKS") != nullptr) {
      log.warning << "PP_NODE_CAPACITY_LINKS is ignored: PP_NODE_LIMITS_MAX_LINKS is set; remove the old name";
    } else if (const auto links = ParseLimit(old_links, LimitRange::Positive, std::numeric_limits<int64_t>::max())) {
      limits.max_links = static_cast<size_t>(*links);
      log.warning << "PP_NODE_CAPACITY_LINKS is deprecated: read as PP_NODE_LIMITS_MAX_LINKS=" << *links
                  << "; rename it";
    } else {
      log.warning << "PP_NODE_CAPACITY_LINKS=" << old_links
                  << " is deprecated and not a positive whole number: ignored (use PP_NODE_LIMITS_MAX_LINKS)";
    }
  }
}

std::string Trim(std::string_view in) {
  size_t begin = 0;
  while (begin < in.size() && std::isspace(static_cast<unsigned char>(in[begin]))) {
    ++begin;
  }
  size_t end = in.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(in[end - 1]))) {
    --end;
  }
  return std::string(in.substr(begin, end - begin));
}

std::string ToLowerAscii(std::string_view in) {
  std::string out;
  out.reserve(in.size());
  for (char c : in) {
    out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  return out;
}

} // namespace

std::optional<bool> ParsePpNodeBoolEnv(std::string_view value) {
  const std::string v = ToLowerAscii(Trim(value));
  if (v.empty()) {
    return std::nullopt;
  }
  if (v == "1" || v == "true" || v == "yes" || v == "on") {
    return true;
  }
  if (v == "0" || v == "false" || v == "no" || v == "off") {
    return false;
  }
  return std::nullopt;
}

std::vector<std::string> ParsePpNodeBootstrapPeersCsv(std::string_view csv) {
  std::vector<std::string> out;
  size_t start = 0;
  while (start <= csv.size()) {
    const size_t comma = csv.find(',', start);
    const std::string_view token =
        comma == std::string_view::npos ? csv.substr(start) : csv.substr(start, comma - start);
    std::string peer = Trim(token);
    if (!peer.empty()) {
      out.push_back(std::move(peer));
    }
    if (comma == std::string_view::npos) {
      break;
    }
    start = comma + 1;
  }
  return out;
}

std::string NodeRelayUrlKey(const std::string& url) {
  // Spaces and trailing `/` off, scheme and host lower case, `:443` on https (`:80` on http) as no port.
  std::string key = url;
  while (!key.empty() && (key.back() == '/' || std::isspace(static_cast<unsigned char>(key.back())) != 0)) {
    key.pop_back();
  }
  const size_t start = key.find_first_not_of(" \t");
  key = start == std::string::npos ? std::string() : key.substr(start);
  const size_t scheme_end = key.find("://");
  if (scheme_end == std::string::npos) {
    return key;
  }
  const size_t host_end = std::min(key.find('/', scheme_end + 3), key.size());
  for (size_t i = 0; i < host_end; ++i) {
    key[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(key[i])));
  }
  const std::string scheme = key.substr(0, scheme_end);
  const std::string default_port = scheme == "https" ? ":443" : scheme == "http" ? ":80" : "";
  const std::string authority = key.substr(scheme_end + 3, host_end - scheme_end - 3);
  if (!default_port.empty() && authority.size() > default_port.size() && authority.ends_with(default_port)) {
    key.erase(host_end - default_port.size(), default_port.size());
  }
  return key;
}

std::string NodeRegistrationIdProblem(const ServiceEndpointConfig& registration, const bool developer_build) {
  if (registration.base_url.empty() || RelayId::Parse(registration.relay_id)) {
    return {};
  }
  if (IsPendingRelayId(registration.relay_id)) {
    return "registration.relay_id for " + registration.base_url +
           " is the build's placeholder (\"pending\": that relay's operator set is not made yet): the node does not "
           "register there (set registration.relay_id or PP_NODE_REGISTRATION_RELAY_ID to the relay:… after # in the "
           "relay's link)";
  }
  if (!registration.relay_id.empty()) {
    return "registration.relay_id (PP_NODE_REGISTRATION_RELAY_ID) for " + registration.base_url +
           " is not a relay ID (relay: and 43 base64url characters): the node does not register there";
  }
  if (developer_build) {
    return {};
  }
  return "registration.relay_id (PP_NODE_REGISTRATION_RELAY_ID) is not set for " + registration.base_url +
         ": the node does not register there (set it to the relay:… after # in the relay's link)";
}

void DefaultNodeRegistrationRelayId(ServiceEndpointConfig& registration, const std::string& compiled_prod_relay,
                                    const std::string& compiled_prod_relay_id) {
  if (!registration.relay_id.empty() || compiled_prod_relay.empty()) {
    return;
  }
  if (NodeRelayUrlKey(registration.base_url) == NodeRelayUrlKey(compiled_prod_relay)) {
    registration.relay_id = compiled_prod_relay_id;
  }
}

void ApplyPpNodeConfigEnvOverlays(NodeConfig& config) {
  if (const char* data_dir = EnvOrNull("PP_NODE_DATA_DIR")) {
    config.data_dir = data_dir;
  }
  if (const char* peers = EnvOrNull("PP_NODE_BOOTSTRAP_PEERS")) {
    config.mesh.bootstrap_peers = ParsePpNodeBootstrapPeersCsv(peers);
  }
  if (const char* amp_udp = EnvOrNull("PP_NODE_AMP_UDP_PORT")) {
    try {
      const int port = std::stoi(amp_udp);
      if (port >= 0 && port <= 65535) {
        config.mesh.amp_udp_port = port;
      }
    } catch (...) {
    }
  }
  if (const char* circuit = EnvOrNull("PP_NODE_CAP_CIRCUIT_RELAY")) {
    if (auto parsed = ParsePpNodeBoolEnv(circuit)) {
      config.mesh.capabilities.circuit_relay = *parsed;
    }
  }
  if (const char* media = EnvOrNull("PP_NODE_CAP_MEDIA_RELAY")) {
    if (auto parsed = ParsePpNodeBoolEnv(media)) {
      config.mesh.capabilities.media_relay = *parsed;
    }
  }
  if (const char* dht = EnvOrNull("PP_NODE_CAP_DHT")) {
    if (auto parsed = ParsePpNodeBoolEnv(dht)) {
      config.mesh.capabilities.dht = *parsed;
    }
  }
  if (const char* k = EnvOrNull("PP_NODE_DHT_K")) { // labs: a small k makes lookups walk
    try {
      const int parsed = std::stoi(k);
      if (parsed >= 1 && parsed <= 20) {
        config.mesh.dht.k_bucket_size = parsed;
      }
    } catch (...) {
    }
  }
  ApplyLimitsEnv(config.mesh.limits);
  ApplyCapacityEnv("PP_NODE_CAPACITY_RESERVATIONS", config.mesh.capacity.reservations);
  ApplyCapacityEnv("PP_NODE_CAPACITY_BRIDGES", config.mesh.capacity.bridges);
  ApplyCapacityEnv("PP_NODE_CAPACITY_GROUP_CALLS", config.mesh.capacity.group_calls);
  if (const char* ledger = EnvOrNull("PP_NODE_CAP_LEDGER_GATEWAY")) {
    if (auto parsed = ParsePpNodeBoolEnv(ledger)) {
      config.mesh.capabilities.ledger_gateway = *parsed;
    }
  }
  if (const char* advertise = EnvOrNull("PP_NODE_ADVERTISE_MULTIADDRS")) {
    config.mesh.advertise_multiaddrs = ParsePpNodeBootstrapPeersCsv(advertise);
  }
  if (const char* mesh_publish = EnvOrNull("PP_NODE_MESH_PUBLISH")) {
    if (auto parsed = ParsePpNodeBoolEnv(mesh_publish)) {
      config.mesh.mesh_publish = *parsed;
    }
  } else if (!config.mesh.advertise_multiaddrs.empty()) {
    // Convenience: advertise list implies mesh_node publish for pp-node.
    config.mesh.mesh_publish = true;
  }
  if (const char* heartbeat = EnvOrNull("PP_NODE_MESH_HEARTBEAT")) {
    if (auto parsed = ParsePpNodeBoolEnv(heartbeat)) {
      config.mesh.mesh_heartbeat = *parsed;
    }
  }
  if (const char* registration = EnvOrNull("PP_NODE_REGISTRATION_BASE_URL")) {
    config.registration.base_url = registration;
    config.registration.relay_id.clear(); // the file's (or the build's) relay id is another relay's
  }
  if (const char* relay_id = EnvOrNull("PP_NODE_REGISTRATION_RELAY_ID")) {
    config.registration.relay_id = relay_id;
  }
  if (const char* content_sha256 = EnvOrNull("PP_NODE_RELAY_CONTENT_SHA256")) {
    if (auto parsed = ParsePpNodeBoolEnv(content_sha256)) {
      config.relay_content_sha256 = *parsed;
    }
  }
}

} // namespace pp::node
