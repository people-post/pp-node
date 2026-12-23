// `pp-node operator ledger-certificate` (NodePaymentLedgers.h, projects/relay-payment RP012): a beacon certificate an
// operator hands to the relay's ledger reader, kept as a read would keep it, for a network the relay reads only, and
// never over one it doesn't supersede; what the file says reaches the terminal cleaned.

#include "app/NodePaymentLedgers.h"

#include "ledger/common/BinaryPack.hpp"
#include "ledger/test_chain/TestChain.h"

#include "core/people/card/SharedFile.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

namespace {

using ::pp::ledger::TestChain;
using pp::node::app::KeptLedgerFile;
using pp::node::app::RunLedgerCertificateCommand;

class LedgerCertificateCommandTest : public ::testing::Test {
protected:
  void SetUp() override {
    TestChain::Options options;
    options.programsOn = false;
    auto made = TestChain::create(options);
    ASSERT_TRUE(made) << made.error().message;
    chain_ = std::move(made.value());
    dir_ = (std::filesystem::temp_directory_path() /
            ("pp-node-ledger-cert-" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "-" +
             ::testing::UnitTest::GetInstance()->current_test_info()->name()))
               .string();
    std::filesystem::create_directories(dir_);
    networks_[chain_->networkId()] = pp::node::ledger::NetworkCardInfo{.network_id = chain_->networkId()};
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(dir_, ec);
  }

  /** `record` as a `.ppcert` of `kind`, written to a new file; its path. */
  std::string CertificateFile(const ::pp::ledger::Ledger::Record& record, const std::string& name,
                              const std::string& kind = ::pp::core::kCertificateKindBeacon) {
    const std::string packed = ::pp::ledger::utl::binaryPack(record);
    const std::string path = dir_ + "/" + name;
    std::ofstream(path, std::ios::binary) << ::pp::core::CertificateFileJson(
        {.kind = kind, .note = "test", .certificate = ::pp::core::ByteVector(packed.begin(), packed.end())});
    return path;
  }

  int Run(const std::string& file, const std::map<std::string, pp::node::ledger::NetworkCardInfo>& networks) {
    out_.str("");
    err_.str("");
    return RunLedgerCertificateCommand({file}, dir_ + "/relay", networks, out_, err_);
  }
  int Run(const std::string& file) { return Run(file, networks_); }

  std::string Bytes(const std::string& path) const {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  }
  std::string Kept() const { return KeptLedgerFile(dir_ + "/relay", chain_->networkId()); }

  std::unique_ptr<TestChain> chain_;
  std::string dir_;
  std::map<std::string, pp::node::ledger::NetworkCardInfo> networks_;
  std::ostringstream out_;
  std::ostringstream err_;
};

TEST_F(LedgerCertificateCommandTest, KeepsAHandedCertificateAndNeverTakesTheFileDown) {
  auto rotation = chain_->certifyNextBeacon();
  ASSERT_TRUE(rotation) << rotation.error().message;
  auto takeover = chain_->certifyNextBeacon(0); // vouching for block 0, which the chain holds
  ASSERT_TRUE(takeover) << takeover.error().message;
  const std::string rotation_file = CertificateFile(rotation.value().certificate, "rotation.ppcert");
  const std::string takeover_file = CertificateFile(takeover.value().certificate, "takeover.ppcert");

  EXPECT_EQ(Run(rotation_file, {}), 1);
  EXPECT_NE(err_.str().find("reads no card for"), std::string::npos) << err_.str();
  EXPECT_FALSE(std::filesystem::exists(Kept()));

  const std::string relay_kind =
      CertificateFile(rotation.value().certificate, "relay.ppcert", ::pp::core::kCertificateKindRelay);
  EXPECT_EQ(Run(relay_kind), 1);
  EXPECT_NE(err_.str().find("not a beacon certificate"), std::string::npos) << err_.str();

  ASSERT_EQ(Run(rotation_file), 0) << err_.str();
  EXPECT_NE(out_.str().find("kept generation 2's certificate (a rotation's"), std::string::npos) << out_.str();
  const std::string kept_rotation = Bytes(Kept());
  ASSERT_FALSE(kept_rotation.empty());
  EXPECT_FALSE(std::filesystem::exists(Kept() + ".replaced")) << "nothing was replaced";

  ASSERT_EQ(Run(rotation_file), 0) << err_.str();
  EXPECT_NE(out_.str().find("nothing changed"), std::string::npos) << out_.str();

  ASSERT_EQ(Run(takeover_file), 0) << err_.str();
  EXPECT_NE(out_.str().find("It replaces generation 2's certificate (a rotation's"), std::string::npos) << out_.str();
  EXPECT_NE(out_.str().find("If no read takes it"), std::string::npos) << out_.str();
  EXPECT_TRUE(Bytes(Kept() + ".replaced") == kept_rotation) << "the replaced file, kept beside it";

  const std::string kept_takeover = Bytes(Kept());
  EXPECT_EQ(Run(rotation_file), 1);
  EXPECT_NE(err_.str().find("not written over"), std::string::npos) << err_.str();
  EXPECT_TRUE(Bytes(Kept()) == kept_takeover);
}

TEST_F(LedgerCertificateCommandTest, WhatTheFileSaysReachesTheTerminalCleaned) {
  const std::string path = dir_ + "/odd.ppcert";
  std::ofstream(path, std::ios::binary)
      << R"({"format":"pp-certificate","version":1,"kind":"beacon\u001b[2J\nkind","certificate_b64":"AAAA"})";
  EXPECT_EQ(Run(path), 1);
  EXPECT_EQ(err_.str().find('\x1b'), std::string::npos) << "no control character from the file";
  EXPECT_EQ(err_.str().find("\nkind"), std::string::npos) << "the file's text stays on one line";

  EXPECT_EQ(Run(dir_ + "/absent.ppcert"), 1);
  EXPECT_NE(err_.str().find("absent.ppcert"), std::string::npos) << err_.str();
}

} // namespace
