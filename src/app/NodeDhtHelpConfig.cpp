#include "app/NodeDhtHelpConfig.h"

#include "core/base/EnvRead.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <limits>
#include <string>

namespace pp::node {
namespace {

bool Given(const char* value) {
  return value != nullptr && value[0] != '\0';
}

struct LimitField {
  const char* key; // node.dht.help_limits.<key>
  const char* env; // PP_NODE_DHT_HELP_<FIELD>
  size_t mesh::DhtHelpLimits::* field;
};

constexpr std::array<LimitField, 7> kLimitFields{{
    {"in_flight", "PP_NODE_DHT_HELP_IN_FLIGHT", &mesh::DhtHelpLimits::in_flight},
    {"per_minute", "PP_NODE_DHT_HELP_PER_MINUTE", &mesh::DhtHelpLimits::per_minute},
    {"strangers_in_flight", "PP_NODE_DHT_HELP_STRANGERS_IN_FLIGHT", &mesh::DhtHelpLimits::strangers_in_flight},
    {"strangers_per_minute", "PP_NODE_DHT_HELP_STRANGERS_PER_MINUTE", &mesh::DhtHelpLimits::strangers_per_minute},
    {"network_in_flight", "PP_NODE_DHT_HELP_NETWORK_IN_FLIGHT", &mesh::DhtHelpLimits::network_in_flight},
    {"asker_in_flight", "PP_NODE_DHT_HELP_ASKER_IN_FLIGHT", &mesh::DhtHelpLimits::asker_in_flight},
    {"asker_per_minute", "PP_NODE_DHT_HELP_ASKER_PER_MINUTE", &mesh::DhtHelpLimits::asker_per_minute},
}};

/**
 * The most a limit may be: what a JSON integer holds, and what a count (size_t) holds on this build, so nothing is cut
 * on the way in (on a 32-bit build 2^32 would read as 0).
 */
constexpr uint64_t kMostCount =
    std::min<uint64_t>(static_cast<uint64_t>(INT64_MAX), std::numeric_limits<size_t>::max());

/** A count in decimal digits only, up to kMostCount; nullopt for anything else. */
std::optional<uint64_t> ParseCount(const std::string& text) {
  if (text.empty()) {
    return std::nullopt;
  }
  for (const char c : text) {
    if (!std::isdigit(static_cast<unsigned char>(c))) {
      return std::nullopt;
    }
  }
  uint64_t value = 0;
  const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc() || end != text.data() + text.size() || value > kMostCount) {
    return std::nullopt;
  }
  return value;
}

} // namespace

std::string NodeDhtHelpLimitsProblem(const mesh::DhtHelpLimits& l) {
  if (l.in_flight == 0) {
    return "node.dht.help_limits.in_flight (PP_NODE_DHT_HELP_IN_FLIGHT) is 0; to stop helping, set node.dht.help "
           "(PP_NODE_DHT_HELP) false";
  }
  if (l.per_minute == 0) {
    return "node.dht.help_limits.per_minute (PP_NODE_DHT_HELP_PER_MINUTE) is 0; to stop helping, set node.dht.help "
           "(PP_NODE_DHT_HELP) false";
  }
  if (l.asker_in_flight == 0 || l.asker_per_minute == 0) {
    return "node.dht.help_limits.asker_in_flight and asker_per_minute (PP_NODE_DHT_HELP_ASKER_*) must be at least 1";
  }
  if (l.strangers_in_flight > l.in_flight || l.strangers_per_minute > l.per_minute) {
    return "node.dht.help_limits: strangers_in_flight and strangers_per_minute must not be above in_flight and "
           "per_minute (the strangers share the helper's)";
  }
  if (l.network_in_flight > l.strangers_in_flight) {
    return "node.dht.help_limits: network_in_flight must not be above strangers_in_flight (one network's strangers "
           "share the strangers' pool)";
  }
  if (l.asker_in_flight > l.in_flight || l.asker_per_minute > l.per_minute) {
    return "node.dht.help_limits: asker_in_flight and asker_per_minute must not be above in_flight and per_minute";
  }
  return {};
}

Roe<NodeDhtHelpConfig> ReadNodeDhtHelpConfig(const Object& node_section, const EnvLookup& env, const bool dht_on) {
  NodeDhtHelpConfig out;
  out.help = dht_on; // unset: a node that takes part helps
  const Object* dht = node_section.getObject("dht");
  if (node_section.contains("dht") && dht == nullptr) {
    return Error("node.dht must be an object");
  }
  const char* help_env = env ? env("PP_NODE_DHT_HELP") : nullptr;
  if (Given(help_env)) {
    const auto parsed = ::pp::core::ParseBoolEnv(help_env);
    if (!parsed) {
      return Error(std::string("PP_NODE_DHT_HELP must be true or false, not '") + help_env + "'");
    }
    out.help = *parsed;
  } else if (dht != nullptr && dht->contains("help")) {
    const auto help = dht->getIf<bool>("help");
    if (!help) {
      return Error("node.dht.help must be true or false");
    }
    out.help = *help;
  }

  const Object* limits = dht != nullptr ? dht->getObject("help_limits") : nullptr;
  if (dht != nullptr && dht->contains("help_limits") && limits == nullptr) {
    return Error("node.dht.help_limits must be an object");
  }
  std::array<bool, kLimitFields.size()> set{};
  for (size_t i = 0; i < kLimitFields.size(); ++i) {
    const LimitField& f = kLimitFields[i];
    const char* value = env ? env(f.env) : nullptr;
    if (Given(value)) {
      const auto parsed = ParseCount(value);
      if (!parsed) {
        return Error(std::string(f.env) + " must be a count from 0 to " + std::to_string(kMostCount) + ", not '" +
                     value + "'");
      }
      out.limits.*f.field = static_cast<size_t>(*parsed);
      set[i] = true;
    } else if (limits != nullptr && limits->contains(f.key)) {
      const auto parsed = limits->getNonNegInt(f.key);
      if (!parsed || *parsed > kMostCount) {
        return Error(std::string("node.dht.help_limits.") + f.key + " must be a count from 0 to " +
                     std::to_string(kMostCount));
      }
      out.limits.*f.field = static_cast<size_t>(*parsed);
      set[i] = true;
    }
  }
  // A limit left unset stays within the one it sits under: an operator who lowers the helper's or the strangers' limit
  // need not lower the ones under it too. One that is set and out of order is refused below.
  auto& l = out.limits;
  const auto within = [&](size_t mesh::DhtHelpLimits::* field, const size_t above) {
    for (size_t i = 0; i < kLimitFields.size(); ++i) {
      if (kLimitFields[i].field == field && !set[i] && l.*field > above) {
        l.*field = above;
      }
    }
  };
  within(&mesh::DhtHelpLimits::strangers_in_flight, l.in_flight);
  within(&mesh::DhtHelpLimits::strangers_per_minute, l.per_minute);
  within(&mesh::DhtHelpLimits::network_in_flight, l.strangers_in_flight);
  within(&mesh::DhtHelpLimits::asker_in_flight, l.in_flight);
  within(&mesh::DhtHelpLimits::asker_per_minute, l.per_minute);
  if (std::string problem = NodeDhtHelpLimitsProblem(out.limits); !problem.empty()) {
    return Error(problem);
  }
  return out;
}

} // namespace pp::node
