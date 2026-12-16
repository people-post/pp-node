#include "app/NodeThirdPartyNotices.h"

#include <gtest/gtest.h>

#include <fstream>
#include <iterator>
#include <string>

namespace pp::node {
namespace {

// The text the binary prints is the file the packages carry, byte for byte.
TEST(NodeThirdPartyNoticesTest, TheTextIsTheFileBesideTheBinaries) {
  std::ifstream file(PP_NODE_NOTICES_FILE, std::ios::binary);
  ASSERT_TRUE(file) << PP_NODE_NOTICES_FILE;
  const std::string on_disk{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  EXPECT_EQ(ThirdPartyNotices(), on_disk);
}

// pp-node's own notices come first, then each repository the node is built from (CS023). The ledger joins only a
// build with the ledger role, and pp-specs, which nothing ships, never does.
TEST(NodeThirdPartyNoticesTest, ThisRepositoryFirstThenEachPinnedRepository) {
  const std::string text{ThirdPartyNotices()};
  const auto own = text.find("# Third-party notices: pp-node\n");
  ASSERT_NE(own, std::string::npos);
  for (const char* repo : {"pp-cpp-common", "pp-cpp-crypto", "pp-cpp-mesh-types", "pp-cpp-amp", "pp-cpp-mesh",
                           "pp-cpp-core", "pp-cpp-third-party"}) {
    const auto at = text.find(std::string("# Third-party notices: ") + repo + "\n");
    ASSERT_NE(at, std::string::npos) << repo;
    EXPECT_GT(at, own) << repo;
  }
  EXPECT_EQ(text.find("# Third-party notices: pp-specs"), std::string::npos);
}

} // namespace
} // namespace pp::node
