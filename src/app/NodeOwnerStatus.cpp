#include "app/NodeOwnerStatus.h"

#include "common/CivilTime.h"

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace pp::node {
namespace {

constexpr int64_t kDayMs = 24LL * 60 * 60 * 1000;

std::string Plural(int64_t n, const char* one, const char* many) {
  return std::to_string(n) + " " + (n == 1 ? one : many);
}

/** "3 days", "5 hours", "12 minutes", "less than a minute". */
std::string Span(int64_t ms) {
  const int64_t minutes = ms / 60000;
  if (minutes < 1) {
    return "less than a minute";
  }
  if (minutes < 60) {
    return Plural(minutes, "minute", "minutes");
  }
  if (minutes < 48 * 60) {
    return Plural(minutes / 60, "hour", "hours");
  }
  return Plural(minutes / (24 * 60), "day", "days");
}

/** "2026-12-18 22:41 UTC". */
std::string UtcMinute(int64_t unix_ms) {
  std::tm tm{};
  if (!pp::civil_time::UtcTime(static_cast<time_t>(unix_ms / 1000), &tm)) {
    return {};
  }
  char out[96];
  std::snprintf(out, sizeof out, "%04d-%02d-%02d %02d:%02d UTC", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                tm.tm_hour, tm.tm_min);
  return out;
}

/** "830 kB", "12.4 MB", "1.2 GB" (decimal units, as a phone's data counter). */
std::string Bytes(uint64_t bytes) {
  const char* units[] = {"bytes", "kB", "MB", "GB", "TB"};
  double value = static_cast<double>(bytes);
  size_t unit = 0;
  while (value >= 1000 && unit + 1 < sizeof units / sizeof units[0]) {
    value /= 1000;
    ++unit;
  }
  char out[32];
  if (unit == 0) {
    std::snprintf(out, sizeof out, "%llu bytes", static_cast<unsigned long long>(bytes));
  } else {
    std::snprintf(out, sizeof out, value < 10 ? "%.1f %s" : "%.0f %s", value, units[unit]);
  }
  return out;
}

/** "5 pp_credit" for 500 minor units (two decimals, as the contract's amounts). */
std::string Price(int64_t minor, const std::string& currency) {
  char out[48];
  if (minor % 100 == 0) {
    std::snprintf(out, sizeof out, "%lld", static_cast<long long>(minor / 100));
  } else {
    std::snprintf(out, sizeof out, "%lld.%02lld", static_cast<long long>(minor / 100),
                  static_cast<long long>(minor % 100));
  }
  return std::string(out) + (currency.empty() ? std::string() : " " + currency);
}

} // namespace

std::string UtcMinuteWords(int64_t unix_ms) {
  return UtcMinute(unix_ms);
}

PaymentAnswer PaymentAnswerFor(const NodeOwnerStatus::Payment& payment) {
  if (payment.price_minor <= 0) {
    return {};
  }
  for (const NodeOwnerStatus::Payment::Network& network : payment.networks) {
    if (network.id == payment.offer_network) {
      return network.available ? PaymentAnswer{}
                               : PaymentAnswer{false, network.reason.empty() ? "unavailable" : network.reason};
    }
  }
  return {false, "no_network"};
}

std::vector<OwnerStatusLine> OwnerStatusLines(const NodeOwnerStatus& status, int64_t now_ms) {
  std::vector<OwnerStatusLine> lines;
  std::string up = "Running";
  if (status.started_at_ms > 0 && now_ms >= status.started_at_ms) {
    up += " for " + Span(now_ms - status.started_at_ms) + ", since " + UtcMinute(status.started_at_ms);
  }
  up += ". Version " + status.version + ".";
  up += status.update_due.empty() ? " No update is due." : " An update is due: " + status.update_due;
  lines.push_back({"Up", up});
  if (status.outward) {
    lines.push_back({"Kind", status.outward->view.kind_line});
  }

  const NodeOwnerStatus::InUse& use = status.in_use;
  std::vector<std::string> parts;
  if (use.accounts) {
    parts.push_back(Plural(*use.accounts, "account registered", "accounts registered") +
                    (*use.accounts > 0 ? " (you and your friends)" : ""));
  }
  if (use.messages_held) {
    parts.push_back(Plural(*use.messages_held, "message", "messages") + " waiting to be fetched");
  }
  if (use.calls_now) {
    parts.push_back(Plural(*use.calls_now, "call", "calls") + " relayed now");
  }
  if (use.calls_today) {
    parts.push_back(Plural(static_cast<int64_t>(*use.calls_today), "call", "calls") + " relayed today (UTC)");
  }
  if (use.relayed_bytes_today) {
    parts.push_back(Bytes(*use.relayed_bytes_today) + " of call media relayed today (UTC)");
  }
  if (!parts.empty()) {
    std::string text;
    for (size_t i = 0; i < parts.size(); ++i) {
      text += (i == 0 ? "" : "; ") + parts[i];
    }
    text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
    lines.push_back({"In use", text + "."});
  }

  if (status.payment) {
    const NodeOwnerStatus::Payment& pay = *status.payment;
    std::string text;
    if (pay.price_minor <= 0) {
      text = "Free for your friends: no price is set.";
    } else {
      text = "Your friends pay " + Price(pay.price_minor, pay.currency) + " a month, on " + pay.offer_network + ".";
      const PaymentAnswer answer = PaymentAnswerFor(pay);
      text += answer.can_take
                  ? " The node can count their payments."
                  : " The node can't count payments now (" + answer.why_not + "): friends can't pay until it can.";
    }
    lines.push_back({"Payment", text});
  }

  if (status.store) {
    const NodeOwnerStatus::Store& store = *status.store;
    std::string text;
    if (!store.on) {
      text = "Off (node.store.enabled): your friends can't keep files here.";
    } else {
      text = store.full ? "Full: it takes nothing new. " : "On. ";
      text += Plural(static_cast<int64_t>(store.blobs), "file", "files") + ", " + Bytes(store.bytes) + " of " +
              Bytes(store.budget_bytes);
      if (store.bytes > 0) {
        text += "; the most one account keeps is " +
                std::to_string(store.largest_account_bytes * 100 / std::max<uint64_t>(store.bytes, 1)) + "%";
      }
      text += ". Files move only on direct or punched links";
      text += store.reached_through_public_node
                  ? ": this node is reached only through public nodes, so a friend gets files once their phone is "
                    "punched to it."
                  : ".";
      if (store.damaged_chunks > 0) {
        text += " " + Plural(static_cast<int64_t>(store.damaged_chunks), "damaged piece", "damaged pieces") +
                " waiting for a friend's app to send it again.";
      }
      if (store.reports > 0) {
        text += " " + Plural(static_cast<int64_t>(store.reports), "report", "reports") +
                " of public files waiting (pp-node-plus operator store reports).";
      }
    }
    lines.push_back({"Store", text});
  }

  if (status.ends_at) {
    lines.push_back({"Ending", "You said this relay ends on " + UtcMinute(*status.ends_at) +
                                   ". Your friends' apps tell them, so they can move what it keeps."});
  }
  if (status.outward) {
    for (const NodeParty& party : status.outward->view.parties) {
      lines.push_back({"Talks to", party.note});
    }
    if (const size_t more = status.outward->view.more; more > 0) {
      lines.push_back({"Talks to", "and " + std::to_string(more) + (more == 1 ? " other" : " others") +
                                       ", each contacted once or less often"});
    }
  }
  return lines;
}

void AddOwnerStatus(Object& into, const NodeOwnerStatus& status) {
  into.set("version", status.version);
  into.set("started_at_ms", status.started_at_ms);
  if (!status.update_due.empty()) {
    into.set("update_due", status.update_due);
  }
  Object use;
  if (status.in_use.accounts) {
    use.set("accounts", *status.in_use.accounts);
  }
  if (status.in_use.messages_held) {
    use.set("messages_held", *status.in_use.messages_held);
  }
  if (status.in_use.calls_now) {
    use.set("calls_now", *status.in_use.calls_now);
  }
  if (status.in_use.calls_today) {
    use.set("calls_today", *status.in_use.calls_today);
  }
  if (status.in_use.relayed_bytes_today) {
    use.set("relayed_bytes_today", *status.in_use.relayed_bytes_today);
  }
  into.set("in_use", use);
  if (status.payment) {
    const NodeOwnerStatus::Payment& pay = *status.payment;
    Object payment;
    payment.set("price_minor", pay.price_minor);
    if (!pay.currency.empty()) {
      payment.set("currency", pay.currency);
    }
    if (!pay.offer_network.empty()) {
      payment.set("network", pay.offer_network);
    }
    const PaymentAnswer answer = PaymentAnswerFor(pay);
    payment.set("can_take_payment", answer.can_take);
    if (!answer.why_not.empty()) {
      payment.set("why_not", answer.why_not);
    }
    std::vector<Value> networks;
    for (const NodeOwnerStatus::Payment::Network& network : pay.networks) {
      Object row;
      row.set("network", network.id);
      row.set("available", network.available);
      if (!network.reason.empty()) {
        row.set("reason", network.reason);
      }
      networks.push_back(ObjectValue(row));
    }
    payment.set("networks", ArrayValue(std::move(networks)));
    into.set("payment", payment);
  }
  if (status.store) {
    const NodeOwnerStatus::Store& s = *status.store;
    Object store;
    store.set("on", s.on);
    if (s.on) {
      store.set("full", s.full);
      store.set("blobs", static_cast<int64_t>(s.blobs));
      store.set("bytes", static_cast<int64_t>(s.bytes));
      store.set("budget_bytes", static_cast<int64_t>(s.budget_bytes));
      store.set("largest_account_share",
                s.bytes > 0 ? static_cast<double>(s.largest_account_bytes) / static_cast<double>(s.bytes) : 0.0);
      store.set("damaged_chunks", static_cast<int64_t>(s.damaged_chunks));
      store.set("reports", static_cast<int64_t>(s.reports));
    }
    into.set("store", store);
  }
  if (status.ends_at) {
    into.set("ends_at", *status.ends_at);
  }
  if (status.outward) {
    AddNodeParties(into, status.outward->settings, status.outward->view);
  }
}

Object OwnerStatusAnswer(const NodeOwnerStatus& status, const ReachFacts& reach, const int64_t now_ms) {
  Object answer;
  answer.set("schema_version", int64_t{1});
  answer.set("checked_at", now_ms);
  answer.set("version", status.version);
  answer.set("started_at", status.started_at_ms);
  answer.set("update_due", !status.update_due.empty());
  if (status.ends_at) {
    answer.set("ends_at", *status.ends_at);
  }
  Object seen;
  seen.set("answer", ReachWordsFor(reach).answer);
  for (const auto& [key, value] : {std::pair<const char*, const std::string*>{"path", &reach.path},
                                   {"reason", &reach.reason},
                                   {"basis", &reach.basis},
                                   {"mapping", &reach.mapping}}) {
    if (!value->empty()) {
      seen.set(key, *value);
    }
  }
  if (reach.evidence_at_ms > 0 && (reach.path == "direct" || reach.path == "mapped")) {
    seen.set("evidence_at", reach.evidence_at_ms);
  }
  answer.set("reach", seen);
  Object use;
  if (status.in_use.accounts) {
    use.set("accounts", *status.in_use.accounts);
  }
  if (status.in_use.messages_held) {
    use.set("messages_held", *status.in_use.messages_held);
  }
  if (status.in_use.calls_now) {
    use.set("calls_now", *status.in_use.calls_now);
  }
  if (status.in_use.calls_today) {
    use.set("calls_today", static_cast<int64_t>(*status.in_use.calls_today));
  }
  if (status.in_use.relayed_bytes_today) {
    use.set("relayed_bytes_today", static_cast<int64_t>(*status.in_use.relayed_bytes_today));
  }
  answer.set("in_use", use);
  if (status.store) {
    const NodeOwnerStatus::Store& s = *status.store;
    Object store;
    store.set("on", s.on);
    if (s.on) {
      store.set("full", s.full);
      store.set("blobs", static_cast<int64_t>(s.blobs));
      store.set("bytes", static_cast<int64_t>(s.bytes));
      store.set("budget_bytes", static_cast<int64_t>(s.budget_bytes));
    }
    answer.set("store", store);
  }
  return answer;
}

NodeDayCount::NodeDayCount(int64_t started_at_ms) : day_(started_at_ms / kDayMs) {}

uint64_t NodeDayCount::Today(uint64_t total, int64_t now_ms) {
  if (total < last_) { // the counter went back (its server restarted): what it had counted is kept
    carried_ += last_;
  }
  last_ = total;
  const uint64_t counted = carried_ + total;
  const int64_t day = now_ms / kDayMs;
  if (day > day_) {
    day_ = day;
    base_ = last_counted_;
  }
  last_counted_ = counted;
  return counted - base_;
}

} // namespace pp::node
