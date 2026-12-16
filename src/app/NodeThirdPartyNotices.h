#pragma once

#include <string_view>

namespace pp::node {

/**
 * The node's third-party notices: this repository's THIRD_PARTY_NOTICES.md joined with that of every repository the
 * build is made from (pp-specs cpp-source-layout CS023). The same text as the THIRD_PARTY_NOTICES.md each package
 * carries; `pp-node --third-party-notices` prints it. Generated at configure time (cmake/PpNodeNotices.cmake).
 */
std::string_view ThirdPartyNotices();

} // namespace pp::node
