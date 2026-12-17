#include "node/relay/RelayOperatorCommand.h"

#include "core/net/RelayLink.h"

#include "relay/RelayIdentity.h"
#include "core/net/certificate/RelayOwnership.h"
#include "relay/RelayOperator.h"

#include "common/ValueJson.h"
#include "core/people/card/Card.h"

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
  err << (parsed.command.empty() ? std::string("no command") : "unknown command " + parsed.command) << "\n"
      << OperatorUsage();
  return 2;
}

} // namespace pp::node::relay
