#pragma once

#include "node/relay/ServiceSettings.h"

#include "common/Error.h"
#include "common/Value.h"

#include <cstdint>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::mailbox {
using namespace ::pp::core;

/**
 * The mailbox's settings (projects/node-relay NR007; node-services SV007): the node config's `node.mailbox` section,
 * each key with a `PP_NODE_MAILBOX_<KEY>` override (environment over file). On by default, but it runs only while the
 * relay role does (`node.relay.enabled`, off until asked): a relay keeps mail unless its operator turns the mailbox
 * off.
 */
struct MailboxSettings {
  /** `enabled` / PP_NODE_MAILBOX_ENABLED: the relay serves the mailbox. */
  bool enabled = true;
  /** `retention_days` / PP_NODE_MAILBOX_RETENTION_DAYS: how long a record is kept at most (a sender may ask shorter). */
  int64_t retention_days = 7;
  /** `max_records` / PP_NODE_MAILBOX_MAX_RECORDS: records waiting per account. */
  int64_t max_records = 1000;
  /** `max_bytes` / PP_NODE_MAILBOX_MAX_BYTES: bytes waiting per account (the sealed records' sizes). */
  int64_t max_bytes = 16 * 1024 * 1024;
  /** `max_total_bytes` / PP_NODE_MAILBOX_MAX_TOTAL_BYTES: bytes waiting in every mailbox together (the node's budget). */
  int64_t max_total_bytes = int64_t{1024} * 1024 * 1024;

  static constexpr int64_t kMinTotalBytes = 1024 * 1024;
  static constexpr int64_t kMaxTotalBytesCap = int64_t{1024} * 1024 * 1024 * 1024;
  static constexpr int64_t kMaxRetentionDays = 30; // the HTTPS relay's longest
  static constexpr int64_t kMaxRecordsCap = 1'000'000;
  static constexpr int64_t kMinBytes = 256 * 1024; // one sealed record of the largest size (128 KiB) and room
  static constexpr int64_t kMaxBytesCap = int64_t{64} * 1024 * 1024 * 1024;

  using Env = relay::SettingsEnv;

  /**
   * Reads `section` (null: none written) and the environment. A value of the wrong type or outside its bounds is an
   * error naming the key, so a typo never quietly keeps the default; keys it does not know go to `unknown`.
   */
  static Roe<MailboxSettings> Read(const Object* section, const Env& env, std::vector<std::string>* unknown = nullptr);

  /** "on, keeps 7 days, 1000 records / 16 MiB per account, 1024 MiB in all" (for the start log). */
  std::string Describe() const;
};

} // namespace pp::node::mailbox
