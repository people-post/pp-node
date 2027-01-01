#include "node/relay/RelayOperatorCommand.h"

#include "core/net/RelayLink.h"

#include "relay/RelayIdentity.h"
#include "core/net/certificate/RelayOwnership.h"
#include "relay/RelayOperator.h"
#include "node/relay/PaymentStore.h"
#include "node/relay/RegistrationStore.h"
#include "node/TokenUnits.h"
#include "core/net/certificate/NodeRelayRecords.h"

#include "common/ValueJson.h"
#include "core/people/card/Card.h"

#include <charconv>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <system_error>

namespace pp::node::relay {
using namespace ::pp::core;
namespace {

namespace fs = std::filesystem;

struct Args {
  std::string command;
  std::vector<std::string> positional;
  std::optional<std::string> out;
  std::optional<std::string> name;
  std::optional<std::string> operator_key;
  std::optional<std::string> owner;
  std::optional<std::string> account;
  std::optional<std::string> from;
  std::vector<std::string> addrs;
  std::vector<std::string> relays;
  bool new_relay_id = false;
  std::string error;
};

Args Parse(const std::vector<std::string>& args) {
  Args parsed;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& a = args[i];
    const auto value = [&]() -> std::optional<std::string> {
      if (i + 1 >= args.size()) {
        parsed.error = a + " needs a value";
        return std::nullopt;
      }
      return args[++i];
    };
    if (a == "--out") {
      parsed.out = value();
    } else if (a == "--name") {
      parsed.name = value();
    } else if (a == "--operator-key") {
      parsed.operator_key = value();
    } else if (a == "--owner") {
      parsed.owner = value();
    } else if (a == "--account") {
      parsed.account = value();
    } else if (a == "--from") {
      parsed.from = value();
    } else if (a == "--addr") {
      if (auto addr = value()) {
        parsed.addrs.push_back(*addr);
      }
    } else if (a == "--relay") {
      if (auto relay = value()) {
        parsed.relays.push_back(*relay);
      }
    } else if (a == "--new-relay-id") {
      parsed.new_relay_id = true;
    } else if (a.rfind("--", 0) == 0) {
      parsed.error = "unknown option " + a;
    } else if (parsed.command.empty()) {
      parsed.command = a;
    } else {
      parsed.positional.push_back(a);
    }
    if (!parsed.error.empty()) {
      break;
    }
  }
  return parsed;
}

/** `inner` is `outer` or under it (both as they resolve now). */
bool IsInside(const std::string& inner, const std::string& outer) {
  std::error_code ec;
  const fs::path a = fs::weakly_canonical(fs::absolute(inner, ec), ec);
  const fs::path b = fs::weakly_canonical(fs::absolute(outer, ec), ec);
  auto ia = a.begin();
  for (auto ib = b.begin(); ib != b.end(); ++ib, ++ia) {
    if (ia == a.end() || *ia != *ib) {
      return false;
    }
  }
  return true;
}

int64_t Now(const OperatorNode& node) {
  return node.clock ? node.clock() : 0;
}

void SayInstalled(const InstalledCertificate& installed, const std::string& relay_dir, std::ostream& out) {
  out << "Installed certificate " << installed.certificate->body.sequence << " of relay "
      << installed.certificate->relay_id.ToString() << " as "
      << (fs::path(relay_dir) / kRelayCertificateFileName).string() << ".\n";
  if (const auto owner = RelayCertificateOwner(*installed.certificate)) {
    out << "Its owner is " << *owner << ": that account registers without an invite and invites the others.\n";
  } else {
    out << "It names no owner, so the relay admits no one (self-certify --owner account:…).\n";
  }
  if (installed.new_relay_id) {
    out << "This relay has a new relay id: give contacts its new link (clients that pinned the old id refuse it).\n";
  }
  out << "Start (or restart) the node: it serves it as relay_identity.\n";
}

/** Unix ms as `YYYY-MM-DDTHH:MM:SSZ`. */
std::string UtcText(const int64_t ms) {
  using namespace std::chrono;
  const sys_time<milliseconds> at{milliseconds(ms)};
  const auto day = floor<days>(at);
  const year_month_day date(day);
  const hh_mm_ss time(floor<seconds>(at - day));
  char text[32];
  std::snprintf(text, sizeof(text), "%04d-%02u-%02uT%02d:%02d:%02dZ", static_cast<int>(date.year()),
                static_cast<unsigned>(date.month()), static_cast<unsigned>(date.day()),
                static_cast<int>(time.hours().count()), static_cast<int>(time.minutes().count()),
                static_cast<int>(time.seconds().count()));
  return text;
}

std::optional<uint64_t> ParseU64(const std::string& text) {
  uint64_t value = 0;
  const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), value);
  if (ec != std::errc() || end != text.data() + text.size() || text.empty()) {
    return std::nullopt;
  }
  return value;
}

/**
 * The payment store, if the relay has one: none is made here (a relay that never held an offer has nothing to show).
 * The node is stopped, so nothing else has it open.
 */
Roe<std::unique_ptr<PaymentStore>> OpenPayments(const OperatorNode& node, std::ostream& out) {
  if (!fs::exists(fs::path(node.relay_dir) / PaymentStore::kFileName)) {
    out << "no payments kept: this relay has held no offer\n";
    return std::unique_ptr<PaymentStore>();
  }
  return PaymentStore::Open(node.relay_dir);
}

/** `offers`: the offers this relay holds, as its owner signed them. */
int Offers(const OperatorNode& node, std::ostream& out, std::ostream& err) {
  auto store = OpenPayments(node, out);
  if (!store) {
    err << store.error().message << "\n";
    return 1;
  }
  if (!*store) {
    return 0;
  }
  auto held = (*store)->Offers();
  if (!held) {
    err << held.error().message << "\n";
    return 1;
  }
  if (held->empty()) {
    out << "no offer: the relay is free to everyone it admits\n";
    return 0;
  }
  for (const HeldOffer& h : *held) {
    out << (h.who == 2 ? "anyone" : "friends") << ": issued " << UtcText(h.issued_at_ms);
    const auto parsed = TryParseObject(h.record);
    auto offer = parsed ? core::RelayOfferFromJson(*parsed) : Roe<core::RelayOffer>(Error("not JSON"));
    if (!offer) {
      out << "; unreadable (" << offer.error().message << ")\n";
    } else if (!core::RelayOfferIsPriced(*offer)) {
      out << "; free\n";
    } else {
      out << "; " << AmountText(offer->price_minor, offer->currency) << " a month";
      if (auto pay_to = core::RelayOfferPayment(*offer)) {
        out << ", paid to account " << pay_to->account << " on " << pay_to->network_id;
      }
      out << "\n";
    }
    out << "  limits: " << (offer ? std::to_string(offer->retention_days) : std::string("?")) << " days, "
        << (offer ? std::to_string(offer->max_records) : std::string("?")) << " records, "
        << (offer ? std::to_string(offer->max_bytes) : std::string("?")) << " bytes\n";
    out << "  " << h.record << "\n";
  }
  return 0;
}

std::string QuoteState(const PaymentQuote& q, const int64_t now) {
  if (q.credited_ms) {
    return "credited " + UtcText(*q.credited_ms);
  }
  return q.expires_at_ms > now ? "pending until " + UtcText(q.expires_at_ms) : "ended " + UtcText(q.expires_at_ms);
}

/** `payments reread <network> <pay_to> --from <height>`: moves a cursor back (after the ledger's history was doubted). */
int Reread(const Args& args, PaymentStore& store, std::ostream& out, std::ostream& err) {
  const auto pay_to = args.positional.size() == 3 ? ParseU64(args.positional[2]) : std::nullopt;
  const auto from = args.from ? ParseU64(*args.from) : std::nullopt;
  if (!pay_to || !from) {
    err << "usage: pp-node operator payments reread <network> <pay_to account> --from <height>\n";
    return 2;
  }
  const PaymentTarget target{.network = args.positional[1], .pay_to = *pay_to};
  auto held = store.Cursor(target);
  if (!held) {
    err << held.error().message << "\n";
    return 1;
  }
  if (!*held) {
    err << "no cursor for account " << *pay_to << " on " << target.network
        << ": no reference to it is open, so there is nothing to read\n";
    return 1;
  }
  // From a block with no hash before it: the first read checks no link, as a new cursor's (transfers counted before
  // are not counted again: each is counted once per network and genesis).
  if (auto put = store.PutCursor(target, PaymentCursor{.next_height = *from, .last_hash = {}}); !put) {
    err << put.error().message << "\n";
    return 1;
  }
  out << "account " << *pay_to << " on " << target.network << ": reading from block " << *from << " (was "
      << (*held)->next_height << ") at the next start\n";
  return 0;
}

/** `payments [--account <id>]`: paid time, quotes and where the relay reads each ledger. */
int Payments(const Args& args, const OperatorNode& node, std::ostream& out, std::ostream& err) {
  const bool reread = !args.positional.empty() && args.positional[0] == "reread";
  if (!args.positional.empty() && !reread) {
    err << "unknown payments command " << args.positional[0] << "\n" << OperatorUsage();
    return 2;
  }
  auto store = OpenPayments(node, out);
  if (!store) {
    err << store.error().message << "\n";
    return 1;
  }
  if (!*store) {
    return reread ? 1 : 0;
  }
  if (reread) {
    return Reread(args, **store, out, err);
  }
  const int64_t now = Now(node);
  auto paid = (*store)->Paid();
  auto quotes = args.account ? (*store)->Quotes(*args.account) : (*store)->AllQuotes();
  auto cursors = (*store)->Cursors();
  if (!paid || !quotes || !cursors) {
    err << (!paid ? paid.error() : !quotes ? quotes.error() : cursors.error()).message << "\n";
    return 1;
  }
  out << "paid time:\n";
  int shown = 0;
  for (const auto& [account, until] : *paid) {
    if (!args.account || *args.account == account) {
      out << "  " << account << " until " << UtcText(until) << (until <= now ? " (over)" : "") << "\n";
      ++shown;
    }
  }
  if (shown == 0) {
    out << "  none\n";
  }
  out << "quotes:\n";
  for (const PaymentQuote& q : *quotes) {
    // A quote is in the native token, the only currency a priced offer is paid in.
    out << "  " << q.reference << " " << q.account_id << ": " << q.periods << " period(s), "
        << AmountInUnits(q.received, TokenDecimals(kNativeTokenId)) << " of " << AmountText(q.amount, kNativeTokenId)
        << " to account " << q.pay_to << " on " << q.network << "; " << QuoteState(q, now) << "\n";
  }
  if (quotes->empty()) {
    out << "  none\n";
  }
  if (!args.account) {
    out << "reading:\n";
    for (const auto& [target, cursor] : *cursors) {
      out << "  account " << target.pay_to << " on " << target.network << " from block " << cursor.next_height << "\n";
    }
    if (cursors->empty()) {
      out << "  nothing (no reference open)\n";
    }
  }
  return 0;
}

/**
 * The registration store, if the relay keeps one: none is made here (a relay that admitted no one has nothing to show).
 * The node is stopped, so nothing else has it open.
 */
Roe<std::unique_ptr<RegistrationStore>> OpenRegistrations(const OperatorNode& node, std::ostream& out) {
  if (!fs::exists(fs::path(node.relay_dir) / RegistrationStore::kFileName)) {
    out << "no one registered: this relay keeps no registrations\n";
    return std::unique_ptr<RegistrationStore>();
  }
  return RegistrationStore::Open(node.relay_dir, node.clock);
}

/** The owner the installed certificate names; none without one (or one this node can't read). */
std::optional<std::string> InstalledOwner(const OperatorNode& node) {
  const std::string path = (fs::path(node.relay_dir) / kRelayCertificateFileName).string();
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    return std::nullopt;
  }
  const auto certificate = LoadRelayCertificate(path, node.peer_id, Now(node));
  return certificate ? RelayCertificateOwner(**certificate) : std::nullopt;
}

/**
 * `members`: who is registered here (NR008): the account, its nickname, when this relay admitted it, its end, and its
 * standing: the owner, a member (renews with no invite), revoked (collect-only), or admitted under another owner
 * (needs this owner's invite).
 */
int Members(const OperatorNode& node, std::ostream& out, std::ostream& err) {
  auto store = OpenRegistrations(node, out);
  if (!store) {
    err << store.error().message << "\n";
    return 1;
  }
  if (!*store) {
    return 0;
  }
  auto all = (*store)->ListRegistrations();
  if (!all) {
    err << all.error().message << "\n";
    return 1;
  }
  const int64_t now = Now(node);
  const auto owner = InstalledOwner(node);
  // Another owner's file: the next start counts every member as admitted under the owner before.
  std::optional<int64_t> since;
  if (owner) {
    auto kept = KeptRelayOwnerSince(node.relay_dir, *owner);
    if (!kept) {
      err << kept.error().message << "\n";
      return 1;
    }
    if (kept->same_owner) {
      since = kept->since_ms;
    }
  }
  if (!owner) {
    out << "the certificate names no owner: the relay admits no one, and no one renews\n";
  }
  for (const Registration& r : *all) {
    auto revoked_at = (*store)->RevokedAt(r.account_id);
    if (!revoked_at) {
      err << revoked_at.error().message << "\n";
      return 1;
    }
    std::string standing;
    if (owner && r.account_id == *owner) {
      standing = "owner";
    } else if (r.collect_only || (*revoked_at != 0 && r.admitted_at_ms <= *revoked_at)) {
      standing = "revoked (collects its mail; an invite admits it again)";
    } else if (!since || r.registered_at_ms < *since) {
      standing = "admitted under another owner (needs this owner's invite)";
    } else {
      standing = "member";
    }
    out << r.account_id << (r.nickname.empty() ? std::string() : " \"" + r.nickname + "\"") << "\n"
        << "  registered " << UtcText(r.registered_at_ms) << ", until " << UtcText(r.expires_at_ms)
        << (r.expires_at_ms <= now ? " (over: an invite admits it again)" : "") << "\n"
        << "  " << standing << "\n";
  }
  if (all->empty()) {
    out << "no one registered\n";
  }
  return 0;
}

/**
 * `remove <account>`: the owner's revoke, offline (NR008): the account can't renew or register again without a new
 * invite, and takes no new mail; it still collects what waits for it. The relay's receipt revoke and its services'
 * clean-up are not run (the node is stopped): its kept mail and files go with their grace.
 */
int Remove(const Args& args, const OperatorNode& node, std::ostream& out, std::ostream& err) {
  if (args.positional.size() != 1) {
    err << "usage: pp-node operator remove <account>\n";
    return 2;
  }
  const std::string& account = args.positional[0];
  if (const auto owner = InstalledOwner(node); owner && *owner == account) {
    err << account << " owns this relay: a certificate naming another owner replaces it\n";
    return 1;
  }
  auto store = OpenRegistrations(node, out);
  if (!store) {
    err << store.error().message << "\n";
    return 1;
  }
  if (!*store) {
    return 1;
  }
  auto held = (*store)->GetRegistration(account);
  if (!held) {
    err << held.error().message << "\n";
    return 1;
  }
  if (!*held) {
    err << "no registration for " << account << " here\n";
    return 1;
  }
  // The remove is this relay's own act, at its own clock: it ends every invite the relay could have taken until now,
  // those issued no later than now plus the skew an invite may run ahead (NODE_RELAY_RECORDS.md § Invite). The owner's
  // clock is not read; an invite the owner issues within about that skew after the remove is refused, and a later one
  // admits.
  if (auto put = (*store)->PutRevocation(account, Now(node) + core::kRelayInviteClockSkewMs); !put) {
    err << put.error().message << "\n";
    return 1;
  }
  if (auto marked = (*store)->SetCollectOnly(account); !marked) {
    err << marked.error().message << "\n";
    return 1;
  }
  out << "removed " << account << ": it collects the mail waiting for it, takes no new mail, and needs a new invite\n"
      << "to register again (its kept mail and files go with their grace)\n";
  return 0;
}

int Request(const Args& args, const OperatorNode& node, std::ostream& out, std::ostream& err) {
  auto signing = LoadOrCreateRelaySigningKey(node.relay_dir);
  if (!signing) {
    err << signing.error().message << "\n";
    return 1;
  }
  auto key = ReadRelaySigningKey(node.relay_dir);
  if (!key || !*key) {
    err << (key ? "the relay's signing key is missing" : key.error().message) << "\n";
    return 1;
  }
  const std::string name = args.name.value_or(DefaultRequestCardName(node.peer_id));
  auto card = OperatorRequestCard(name, RelayHostKeys{node.transport_typed, *signing, node.peer_id}, **key, Now(node));
  if (!card) {
    err << card.error().message << "\n";
    return 1;
  }
  auto fingerprint = TypedKeyFingerprint(*signing);
  if (!fingerprint) {
    err << fingerprint.error().message << "\n";
    return 1;
  }
  const std::string compare = "Its fingerprint is " + *fingerprint +
                              ": read it to the relay's operators, who compare it before they certify this relay.\n";
  if (!args.out) {
    out << *card;
    err << compare;
    return 0;
  }
  // Never over another file, as every tool of the cards program writes (pp-specs contracts/sharing).
  if (fs::exists(*args.out)) {
    err << *args.out << " exists: the request is written to a new file only\n";
    return 1;
  }
  std::ofstream file(*args.out, std::ios::binary);
  if (!(file << *card)) {
    err << "cannot write " << *args.out << "\n";
    return 1;
  }
  out << "Wrote the request card " << *args.out << " (public keys only, signed by this relay's signing key): give it "
      << "to the relay's operators.\n"
      << compare;
  return 0;
}

int Install(const Args& args, const OperatorNode& node, std::ostream& out, std::ostream& err) {
  if (args.positional.size() != 1) {
    err << "install takes one file: the certificate\n";
    return 2;
  }
  std::ifstream in(args.positional.front(), std::ios::binary);
  if (!in) {
    err << "cannot read " << args.positional.front() << "\n";
    return 1;
  }
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  auto installed = InstallRelayCertificate(text, node.relay_dir, node.peer_id, Now(node), args.new_relay_id);
  if (!installed) {
    err << installed.error().message << "\n";
    return 1;
  }
  SayInstalled(*installed, node.relay_dir, out);
  return 0;
}

int SelfCertify(const Args& args, const OperatorNode& node, std::ostream& out, std::ostream& err) {
  if (!args.operator_key || args.operator_key->empty()) {
    err << "self-certify needs --operator-key <file> (made the first time, outside the node's data folder)\n";
    return 2;
  }
  const std::string& key_path = *args.operator_key;
  if (IsInside(key_path, node.data_dir)) {
    err << "the operator key must not be in the node's data folder (" << node.data_dir
        << "): it certifies the node, so it lives apart from the node's own keys\n";
    return 1;
  }
  std::error_code ec;
  const bool existed = fs::exists(key_path, ec);
  auto key = existed ? ReadOperatorKeyFile(key_path) : CreateOperatorKeyFile(key_path);
  if (!key) {
    err << key.error().message << "\n";
    return 1;
  }
  auto signing = LoadOrCreateRelaySigningKey(node.relay_dir);
  if (!signing) {
    err << signing.error().message << "\n";
    return 1;
  }
  std::shared_ptr<const core::RelayCertificate> held;
  const std::string held_path = (fs::path(node.relay_dir) / kRelayCertificateFileName).string();
  if (fs::exists(held_path, ec)) {
    if (auto read = LoadRelayCertificate(held_path, node.peer_id, Now(node))) {
      held = std::move(*read);
    }
  }
  const RelayHostKeys keys{node.transport_typed, *signing, node.peer_id};
  // Another key's relay held: a new relay (only when asked), its certificate from sequence 1.
  const bool other_relay = held && held->relay_id != MakeOperatorSet(1, {key->typed_public_key})->Id();
  if (other_relay && !args.new_relay_id) {
    err << "the certificate installed is of relay " << held->relay_id.ToString()
        << ", not of this operator key's: --new-relay-id makes a new relay (contacts need its new link)\n";
    return 1;
  }
  auto certificate =
      SelfCertifyRelay(*key, keys, other_relay ? nullptr : held.get(), Now(node), args.owner.value_or(""));
  if (!certificate) {
    err << certificate.error().message << "\n";
    return 1;
  }
  auto installed = InstallRelayCertificate(*certificate, node.relay_dir, node.peer_id, Now(node), args.new_relay_id);
  if (!installed) {
    err << installed.error().message << "\n";
    return 1;
  }
  if (!existed) {
    out << "Made the operator key " << key_path
        << ". Move it off this machine and keep it private: you need it again for the next certificate (a new host "
           "key), and whoever has it can certify this relay.\n";
  }
  SayInstalled(*installed, node.relay_dir, out);
  return 0;
}

/** `link`: the relay's link (pp-specs contracts/relay/LINK.md), alone on stdout so a script can take it. */
int Link(const Args& args, const OperatorNode& node, std::ostream& out, std::ostream& err) {
  const std::string path = (fs::path(node.relay_dir) / kRelayCertificateFileName).string();
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    err << "no certificate is installed: certify this relay first (self-certify, or request and install)\n";
    return 1;
  }
  auto certificate = LoadRelayCertificate(path, node.peer_id, Now(node));
  if (!certificate) {
    err << certificate.error().message << "\n";
    return 1;
  }
  if (((*certificate)->body.Bindings() & kRelayBindingAmp) == 0) {
    err << "the certificate installed does not say this relay serves Amp: a link is for an Amp relay\n";
    return 1;
  }
  const std::vector<std::string>& given = args.addrs.empty() ? node.advertise_addrs : args.addrs;
  const NodeRelayLink link{.peer_id = node.peer_id,
                           .relay_id = (*certificate)->relay_id,
                           .addrs = RelayDialHints(node.peer_id, given),
                           .relays = RelayLinkRelays(node.peer_id, args.relays)};
  auto text = EncodeRelayLink(link);
  if (!text) {
    err << text.error().message << "\n";
    return 1;
  }
  if (link.relays.size() < args.relays.size()) {
    err << "left out " << (args.relays.size() - link.relays.size())
        << " relay(s): not a PeerId, this relay's own, a repeat, or past the fourth\n";
  }
  if (link.addrs.empty() && !link.relays.empty()) {
    // reached through its relays: no address needed
  } else if (link.addrs.empty()) {
    err << "no address in the link: an app finds this relay only if the mesh already knows its PeerId; add "
           "--addr <public multiaddr> (or set mesh.advertise_multiaddrs)\n";
  } else if (link.addrs.size() < given.size()) {
    err << "left out " << (given.size() - link.addrs.size())
        << " address(es): another PeerId's, too long, or past the fourth\n";
  }
  out << *text << "\n";
  return 0;
}

} // namespace

std::string OperatorUsage() {
  return "Usage: pp-node operator <command> [options]   (the node stopped; its PIN as for a start)\n"
         "  request [--out <file>.ppcard] [--name <name>]\n"
         "                               this relay's public keys as a card signed by its signing key, for its\n"
         "                               operators to certify (a new file); its fingerprint, for them to compare\n"
         "  install <file> [--new-relay-id]\n"
         "                               check a certificate (.ppcert, or the text form) and install it (served as\n"
         "                               relay_identity)\n"
         "  self-certify --operator-key <file> [--owner account:…] [--new-relay-id]\n"
         "                               one person, one key: sign the next certificate and install it\n"
         "                               (the key file is made the first time; keep it off the machine)\n"
         "  link [--addr <multiaddr>]… [--relay <PeerId>]…\n"
         "                               this relay's link for the app (Add a relay), from its certificate;\n"
         "                               the hints default to mesh.advertise_multiaddrs; --relay names a relay\n"
         "                               holding its reservation (a running node's page and claim code name them)\n"
         "  members                      who is registered here, and whether each renews with no invite\n"
         "  remove <account>             revoke an account here, as the owner's revoke does: it collects its\n"
         "                               waiting mail, takes no new mail and needs a new invite\n"
         "  offers                       the offers this relay holds, as its owner signed them\n"
         "  payments [--account <id>]    paid time, quotes, and where each ledger is read from\n"
         "  payments reread <network> <pay_to> --from <height>\n"
         "                               read that account's transfers again from <height>, after the ledger's\n"
         "                               history was in doubt (nothing is counted twice)\n"
         "An operator app reads the request and writes the certificate the same way.\n";
}

int RunOperatorCommand(const std::vector<std::string>& args, const OperatorNode& node, std::ostream& out,
                       std::ostream& err) {
  const Args parsed = Parse(args);
  if (!parsed.error.empty()) {
    err << parsed.error << "\n" << OperatorUsage();
    return 2;
  }
  if (parsed.command == "request") {
    return Request(parsed, node, out, err);
  }
  if (parsed.command == "install") {
    return Install(parsed, node, out, err);
  }
  if (parsed.command == "self-certify") {
    return SelfCertify(parsed, node, out, err);
  }
  if (parsed.command == "link") {
    return Link(parsed, node, out, err);
  }
  if (parsed.command == "members") {
    return Members(node, out, err);
  }
  if (parsed.command == "remove") {
    return Remove(parsed, node, out, err);
  }
  if (parsed.command == "offers") {
    return Offers(node, out, err);
  }
  if (parsed.command == "payments") {
    return Payments(parsed, node, out, err);
  }
  err << (parsed.command.empty() ? std::string("no command") : "unknown command " + parsed.command) << "\n"
      << OperatorUsage();
  return 2;
}

} // namespace pp::node::relay
