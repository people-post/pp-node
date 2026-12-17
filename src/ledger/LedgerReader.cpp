#include "node/ledger/LedgerReader.h"

#include "ledger/client/Client.h"
#include "ledger/client/NetworkCard.h"
#include "ledger/ledger/Ledger.h"
#include "ledger/network/HostedAmpRuntime.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <utility>

namespace pp::node::ledger {
using namespace ::pp::core;
namespace {

namespace fs = std::filesystem;
using Client = ::pp::ledger::Client;

constexpr std::chrono::milliseconds kRequestTimeout{5000};

int HexDigit(const char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

std::string Doubt(const Client::BeaconState& s) {
  if (s.equivocation) {
    return "the beacon signed two blocks at height " + std::to_string(s.equivocation->height());
  }
  if (s.recovery) {
    return "a recovery of the beacon is pending";
  }
  return {};
}

} // namespace

std::optional<std::string> GenesisFromHex(const std::string& hex) {
  if (hex.size() != 64) {
    return std::nullopt;
  }
  std::string raw;
  raw.reserve(32);
  for (size_t i = 0; i < hex.size(); i += 2) {
    const int hi = HexDigit(hex[i]);
    const int lo = HexDigit(hex[i + 1]);
    if (hi < 0 || lo < 0) {
      return std::nullopt;
    }
    raw.push_back(static_cast<char>((hi << 4) | lo));
  }
  return raw;
}

std::map<std::string, NetworkCardInfo> ReadNetworkCards(const std::string& folder, std::vector<std::string>* problems) {
  std::map<std::string, NetworkCardInfo> cards;
  std::map<std::string, bool> conflicting;
  std::error_code ec;
  if (folder.empty() || !fs::is_directory(folder, ec)) {
    return cards;
  }
  std::vector<fs::path> files;
  for (const auto& entry : fs::directory_iterator(folder, ec)) {
    if (entry.is_regular_file(ec) && entry.path().extension() == ".json") {
      files.push_back(entry.path());
    }
  }
  std::sort(files.begin(), files.end());
  for (const auto& file : files) {
    std::ifstream in(file, std::ios::binary);
    std::ostringstream text;
    text << in.rdbuf();
    auto card = ::pp::ledger::NetworkCard::fromJson(text.str());
    if (!card) {
      if (problems) {
        problems->push_back(file.string() + ": not a network card: " + card.error().message);
      }
      continue;
    }
    NetworkCardInfo info{.network_id = card->networkId, .genesis_hash = card->genesisHash, .nodes = card->nodes};
    auto [it, added] = cards.try_emplace(info.network_id, info);
    if (added) {
      continue;
    }
    if (it->second.genesis_hash != info.genesis_hash) {
      conflicting[info.network_id] = true;
      continue;
    }
    for (auto& node : info.nodes) { // the same network twice: its nodes together
      if (std::find(it->second.nodes.begin(), it->second.nodes.end(), node) == it->second.nodes.end()) {
        it->second.nodes.push_back(std::move(node));
      }
    }
  }
  for (const auto& [network, _] : conflicting) {
    cards.erase(network);
    if (problems) {
      problems->push_back(folder + ": two cards for network " + network +
                          " name different genesis hashes; neither "
                          "is used");
    }
  }
  return cards;
}

struct ChainReader::Impl {
  std::mutex mu;
  std::unique_ptr<::pp::ledger::network::HostedAmpRuntime> runtime;
  std::vector<std::string> nodes;
  std::vector<std::unique_ptr<Client>> clients; // one per node, made on first use
  size_t current = 0;
  bool closed = false;

  // The client for the current node; an error when it can't be made.
  Roe<Client*> Current() {
    if (closed) {
      return Error("the ledger reader is closed");
    }
    auto& client = clients[current];
    if (!client) {
      auto made = std::make_unique<Client>();
      made->attachAmpTransport(*runtime, "node");
      made->setRequestTimeout(kRequestTimeout);
      if (auto dial = made->setAmpPeer("node", nodes[current]); !dial) {
        Next();
        return Error("ledger node " + nodes[current] + ": " + dial.error().message);
      }
      client = std::move(made);
    }
    return client.get();
  }

  void Next() { current = (current + 1) % nodes.size(); }
};

ChainReader::ChainReader(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

ChainReader::~ChainReader() {
  Close();
}

Roe<std::unique_ptr<ChainReader>> ChainReader::Open(mesh::MeshHost& mesh, std::vector<std::string> nodes) {
  if (nodes.empty()) {
    return Error("no ledger node to read");
  }
  auto guest = mesh.AmpGuest();
  if (!guest) {
    return Error("the mesh is not started");
  }
  auto impl = std::make_unique<Impl>();
  impl->runtime = std::make_unique<::pp::ledger::network::HostedAmpRuntime>(
      ::pp::ledger::network::HostedAmpRuntime::Host{*guest, [&mesh]() { return mesh.AmpListenMultiaddr(); }});
  impl->clients.resize(nodes.size());
  impl->nodes = std::move(nodes);
  return std::unique_ptr<ChainReader>(new ChainReader(std::move(impl)));
}

void ChainReader::Close() {
  const std::lock_guard<std::mutex> lock(impl_->mu);
  if (impl_->closed) {
    return;
  }
  impl_->closed = true;
  impl_->runtime->closeHosted();
  impl_->clients.clear();
}

Roe<ChainStatus> ChainReader::Status() {
  const std::lock_guard<std::mutex> lock(impl_->mu);
  auto client = impl_->Current();
  if (!client) {
    return client.error();
  }
  auto state = (*client)->fetchBeaconState();
  if (!state) {
    impl_->Next();
    return Error(state.error().message);
  }
  ChainStatus out{.network_id = state->networkId, .finalized_height = state->finalizedHeight};
  if (auto doubt = Doubt(*state); !doubt.empty()) {
    out.doubt = std::move(doubt);
  }
  return out;
}

Roe<ChainTransfersPage> ChainReader::TransfersTo(const uint64_t account, const uint64_t from, const std::string& after,
                                                 const bool through_tip) {
  const std::lock_guard<std::mutex> lock(impl_->mu);
  auto client = impl_->Current();
  if (!client) {
    return client.error();
  }
  Client::TransfersToRequest request;
  request.accountId = account;
  request.fromHeight = from;
  request.afterHash = after;
  request.throughTip = through_tip;
  auto page = (*client)->fetchTransfersTo(request);
  if (!page) {
    impl_->Next();
    return Error(page.error().message);
  }
  ChainTransfersPage out{.network_id = page->networkId,
                         .genesis_hash = page->genesisHash,
                         .finalized_height = std::nullopt,
                         .rewound = page->rewound,
                         .transfers = {},
                         .next_height = page->nextHeight,
                         .last_hash = page->lastHash};
  if (page->hasFinalized) {
    out.finalized_height = page->finalizedHeight;
  }
  for (const auto& t : page->transfers) {
    out.transfers.push_back(ChainTransfer{.height = t.height,
                                          .index = t.index,
                                          .is_transfer = t.type == ::pp::ledger::Ledger::T_DEFAULT,
                                          .token_id = t.tokenId,
                                          .amount = t.amount,
                                          .meta = t.meta,
                                          .final_at = t.finalAt});
  }
  return out;
}

Roe<bool> ChainReader::AccountExists(const uint64_t account) {
  const std::lock_guard<std::mutex> lock(impl_->mu);
  auto client = impl_->Current();
  if (!client) {
    return client.error();
  }
  auto found = (*client)->fetchUserAccount(account);
  if (found) {
    return true;
  }
  if (found.error().code == Client::E_ACCOUNT_NOT_FOUND) {
    return false;
  }
  impl_->Next();
  return Error(found.error().message);
}

} // namespace pp::node::ledger
