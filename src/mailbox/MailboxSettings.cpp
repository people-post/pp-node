#include "node/mailbox/MailboxSettings.h"

namespace pp::node::mailbox {
using namespace ::pp::core;

Roe<MailboxSettings> MailboxSettings::Read(const Object* section, const Env& env, std::vector<std::string>* unknown) {
  MailboxSettings s;
  if (auto r = relay::ReadServiceBool("mailbox", section, env, "enabled", s.enabled); !r) {
    return r.error();
  }
  if (auto r = relay::ReadServiceInt("mailbox", section, env, "retention_days", 1, kMaxRetentionDays, s.retention_days);
      !r) {
    return r.error();
  }
  if (auto r = relay::ReadServiceInt("mailbox", section, env, "max_records", 1, kMaxRecordsCap, s.max_records); !r) {
    return r.error();
  }
  if (auto r = relay::ReadServiceInt("mailbox", section, env, "max_bytes", kMinBytes, kMaxBytesCap, s.max_bytes); !r) {
    return r.error();
  }
  if (auto r = relay::ReadServiceInt("mailbox", section, env, "max_total_bytes", kMinTotalBytes, kMaxTotalBytesCap,
                                     s.max_total_bytes);
      !r) {
    return r.error();
  }
  relay::UnknownServiceKeys(section, {"enabled", "retention_days", "max_records", "max_bytes", "max_total_bytes"},
                            unknown);
  return s;
}

std::string MailboxSettings::Describe() const {
  if (!enabled) {
    return "off (node.mailbox.enabled)";
  }
  return "on, keeps " + std::to_string(retention_days) + " days, " + std::to_string(max_records) + " records / " +
         relay::DescribeBytes(max_bytes) + " per account, " + relay::DescribeBytes(max_total_bytes) + " in all";
}

} // namespace pp::node::mailbox
