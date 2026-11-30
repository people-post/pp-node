#include "domain/relay/RelaySettings.h"

namespace pbr::relay {

Roe<RelaySettings> RelaySettings::Read(const Object* section, const Env& env, std::vector<std::string>* unknown) {
  RelaySettings s;
  if (auto r = ReadServiceBool("relay", section, env, "enabled", s.enabled); !r) {
    return r.error();
  }
  UnknownServiceKeys(section, {"enabled"}, unknown);
  return s;
}

std::string RelaySettings::Describe() const {
  return enabled ? "on" : "off (node.relay.enabled)";
}

} // namespace pbr::relay
