#include "domain/relay/RelaySettings.h"

namespace pbr::relay {

Roe<RelaySettings> RelaySettings::Read(const Object* section, const Env& env, std::vector<std::string>* unknown) {
  RelaySettings s;
  if (auto r = ReadServiceBool("relay", section, env, "enabled", s.enabled); !r) {
    return r.error();
  }
  if (auto r = ReadServiceString("relay", section, env, "certificate", s.certificate); !r) {
    return r.error();
  }
  UnknownServiceKeys(section, {"enabled", "certificate"}, unknown);
  return s;
}

std::string RelaySettings::Describe() const {
  if (!enabled) {
    return "off (node.relay.enabled)";
  }
  return certificate.empty() ? "on, no certificate (node.relay.certificate)" : "on, certificate " + certificate;
}

} // namespace pbr::relay
