#include "app/NodeBootstrap.h"

#include "core/base/Secret.h"
#include "core/crypto/ProfileSecretsEngine.h"
#include "core/people/IdentityStore.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <string>

#include <unistd.h>

namespace pp::node {
namespace {

class NodeProfileCloseTest : public ::testing::Test {
protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() / ("pp-node-profile-close-" + std::to_string(::getpid()) + "-" +
                                                     ::testing::UnitTest::GetInstance()->current_test_info()->name());
    std::filesystem::remove_all(dir_);
    std::filesystem::create_directories(dir_);
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  /** A profile opened as OpenPpNodeProfile leaves it: the vault unlocked, the identity its consumer and loaded. */
  NodeBootstrapResult Opened() const {
    NodeBootstrapResult opened;
    opened.secrets = std::make_unique<ProfileSecretsEngine>();
    EXPECT_TRUE(opened.secrets->Initialize(dir_.string()));
    opened.identity = std::make_unique<IdentityStore>(dir_.string());
    opened.secrets->RegisterDekConsumer(opened.identity.get());
    EXPECT_TRUE(opened.secrets->Unlock(SecretText("482913")));
    EXPECT_TRUE(opened.identity->LoadOrCreate());
    return opened;
  }

  /** Every file under the profile, with its bytes: what is on disk. */
  std::map<std::string, std::string> OnDisk() const {
    std::map<std::string, std::string> files;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir_)) {
      if (entry.is_regular_file()) {
        std::ifstream in(entry.path(), std::ios::binary);
        files[entry.path().string()] = std::string(std::istreambuf_iterator<char>(in), {});
      }
    }
    return files;
  }

  std::filesystem::path dir_;
};

// The identity's DEK is wiped at the close, not left in memory for the result's end: the vault's Shutdown wipes only
// the consumers still registered, and the close unregisters the identity first.
TEST_F(NodeProfileCloseTest, TheIdentityHoldsNoKeyAfterTheClose) {
  NodeBootstrapResult opened = Opened();
  ASSERT_TRUE(opened.identity->Get()) << "open: the identity reads with its key";

  CloseNodeProfile(opened);

  EXPECT_FALSE(opened.identity->Get()) << "closed: no key to read it with";
  EXPECT_FALSE(opened.identity->LoadOrCreate()) << "nor to load it again";
  EXPECT_FALSE(opened.secrets->IsInitialized()) << "the vault is shut";
}

// A second close does nothing, and the identity can go before the vault (the result's own order) once closed.
TEST_F(NodeProfileCloseTest, ASecondCloseDoesNothing) {
  NodeBootstrapResult opened = Opened();
  CloseNodeProfile(opened);
  CloseNodeProfile(opened);
  EXPECT_FALSE(opened.identity->Get());
  opened.identity.reset();
  opened.secrets.reset();
}

// The profile is kept: a close does not lose what was saved, and the next open reads the same identity.
TEST_F(NodeProfileCloseTest, TheNextOpenReadsTheSameIdentity) {
  std::string peer_key;
  {
    NodeBootstrapResult opened = Opened();
    const auto public_key = opened.identity->GetDeviceMlDsaPublicKey();
    ASSERT_TRUE(public_key);
    peer_key.assign(public_key->begin(), public_key->end());
    CloseNodeProfile(opened);
  }
  NodeBootstrapResult again = Opened();
  const auto public_key = again.identity->GetDeviceMlDsaPublicKey();
  ASSERT_TRUE(public_key);
  EXPECT_EQ(std::string(public_key->begin(), public_key->end()), peer_key);
  CloseNodeProfile(again);
}

// What a failed open or start does (its guard): the keys let go, the identity reads nothing, the vault is shut, and
// nothing is written.
TEST_F(NodeProfileCloseTest, ReleasingTheKeysWipesThemAndWritesNothing) {
  NodeBootstrapResult opened = Opened();
  ASSERT_TRUE(opened.identity->Get());
  const auto before = OnDisk();
  ASSERT_FALSE(before.empty());

  ReleaseProfileKeys(opened.secrets.get(), opened.identity.get());

  EXPECT_FALSE(opened.identity->Get()) << "released: no key to read it with";
  EXPECT_FALSE(opened.secrets->IsInitialized()) << "the vault is shut";
  EXPECT_EQ(OnDisk(), before) << "a release saves nothing";
  ReleaseProfileKeys(opened.secrets.get(), opened.identity.get()); // a second release does nothing
  ReleaseProfileKeys(nullptr, nullptr);
  EXPECT_FALSE(opened.identity->Get());
}

// A vault let go before any identity was made (a failed open's first steps): it shuts.
TEST_F(NodeProfileCloseTest, ReleasingAVaultAloneShutsIt) {
  ProfileSecretsEngine secrets;
  ASSERT_TRUE(secrets.Initialize(dir_.string()));
  ASSERT_TRUE(secrets.Unlock(SecretText("482913")));
  ReleaseProfileKeys(&secrets, nullptr);
  EXPECT_FALSE(secrets.IsInitialized());
  EXPECT_FALSE(secrets.IsUnlocked());
}

} // namespace
} // namespace pp::node
