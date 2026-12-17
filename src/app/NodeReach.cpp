#include "app/NodeReach.h"

namespace pp::node {

bool MediaRelayServesOn(const bool configured, const std::string_view path) {
  return configured && path != "relayed";
}

} // namespace pp::node
