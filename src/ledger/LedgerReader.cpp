#include "node/ledger/LedgerReader.h"

#include "ledger/client/NetworkCard.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace pp::node::ledger {
using namespace ::pp::core;
namespace {

namespace fs = std::filesystem;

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

} // namespace pp::node::ledger
