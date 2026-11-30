#include "domain/mailbox/MailboxService.h"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>

#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

using namespace pbr;

namespace {

std::filesystem::path FreshDir() {
  return std::filesystem::temp_directory_path() /
         ("pp-mailbox-service-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
}

} // namespace

// projects/node-services SV007: the mailbox is a service the relay serves; while the role is off it starts nothing,
// whatever its own setting says.
TEST(MailboxServiceTest, WithoutTheRelayRoleItStartsNothingAndMakesNoFolder) {
  relay::RelayService relay;
  mailbox::MailboxService service;
  mailbox::MailboxService::Options options;
  options.work_dir = (FreshDir() / "mailbox").string();
  ASSERT_TRUE(options.settings.enabled) << "on by default";
  ASSERT_TRUE(static_cast<bool>(service.Start(relay, options)));
  EXPECT_FALSE(service.Started());
  EXPECT_EQ(service.Store(), nullptr);
  EXPECT_FALSE(std::filesystem::exists(options.work_dir)) << "no folder, so no dormant data elsewhere";
}

TEST(MailboxServiceTest, StopIsIdempotent) {
  mailbox::MailboxService service;
  EXPECT_FALSE(service.Failure().has_value());
  service.Stop();
  service.Stop();
  EXPECT_FALSE(service.Started());
}
