// pp-node-lab-client: a device for the node lab (tools/lab/README.md; projects/node-lab NL002, NL006). An Amp stack on a
// real UDP socket with the clients a device uses (the mesh's circuit client; the relay protocol's calls over Amp,
// signed under its account), driven by commands on stdin and answering on stdout, one JSON object per line. Its log
// (stderr) names each command. The lines are the lab's contract (NL004): commands and fields are added, never renamed
// or removed, so a released client answers every newer lab.
//
//   pp-node-lab-client [--port N] [--account-seed <64 hex>] [--seed <multiaddr>]... [--udp-receive-buffer-bytes N]
//
// It prints {"event":"ready","ok":true,"peer_id":…,"account":…,"listen":[…]} first; the commands are in
// tools/lab/README.md.

#include "tools/lab-client/LabClient.h"

#include "core/crypto/CryptoUtil.h"

#include "common/ValueJson.h"

#include <sodium.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

namespace {

void PrintUsage(const char* argv0) {
  std::cerr << "Usage: " << argv0
            << " [--port N] [--account-seed <64 hex>] [--seed <multiaddr>]... [--udp-receive-buffer-bytes N]\n"
            << "A device for the node lab: JSON commands on stdin, one per line; answers on stdout (tools/lab).\n";
}

/** The lines stdin gave, read on a thread of their own so the stack keeps turning between commands. */
class Lines {
public:
  void Start() {
    std::thread([this] {
      std::string line;
      while (std::getline(std::cin, line)) {
        const std::lock_guard<std::mutex> lock(mu_);
        lines_.push_back(std::move(line));
      }
      const std::lock_guard<std::mutex> lock(mu_);
      ended_ = true;
    }).detach();
  }
  /** The next line; none while there is none. `ended`: stdin closed and nothing is left. */
  std::optional<std::string> Next(bool& ended) {
    const std::lock_guard<std::mutex> lock(mu_);
    ended = ended_ && lines_.empty();
    if (lines_.empty()) {
      return std::nullopt;
    }
    std::string line = std::move(lines_.front());
    lines_.pop_front();
    return line;
  }

private:
  std::mutex mu_;
  std::deque<std::string> lines_;
  bool ended_ = false;
};

} // namespace

int main(int argc, char** argv) {
  if (sodium_init() < 0) {
    std::cerr << "libsodium did not start\n";
    return 1;
  }
  pp::node::lab::LabClient::Options options;
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
      PrintUsage(argv[0]);
      return 0;
    }
    if (std::strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
      options.port = static_cast<uint16_t>(std::atoi(argv[++i]));
    } else if (std::strcmp(argv[i], "--udp-receive-buffer-bytes") == 0 && i + 1 < argc) {
      options.udp_receive_buffer_bytes = static_cast<size_t>(std::strtoull(argv[++i], nullptr, 10));
    } else if (std::strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
      options.seeds.emplace_back(argv[++i]);
    } else if (std::strcmp(argv[i], "--account-seed") == 0 && i + 1 < argc) {
      auto seed = pp::core::HexToBytes(argv[++i]);
      if (!seed) {
        std::cerr << "--account-seed is not hex\n";
        return 2;
      }
      options.account_seed = std::move(*seed);
    } else {
      PrintUsage(argv[0]);
      return 2;
    }
  }

  std::mutex out_mu;
  const auto emit = [&out_mu](const pp::common::Object& line) {
    const std::lock_guard<std::mutex> lock(out_mu);
    std::cout << pp::common::DumpJson(line) << std::endl;
  };
  pp::node::lab::LabClient client(options, emit);
  const pp::common::Object ready = client.Start();
  emit(ready);
  if (!ready.getIf<bool>("ok").value_or(false)) {
    return 1;
  }

  Lines lines;
  lines.Start();
  while (!client.Quit()) {
    bool ended = false;
    if (auto line = lines.Next(ended)) {
      if (line->find_first_not_of(" \t\r") == std::string::npos) {
        continue;
      }
      const auto command = pp::common::TryParseObject(*line);
      if (!command) {
        pp::common::Object bad;
        bad.set("event", "error");
        bad.set("ok", false);
        bad.set("error", "not a JSON object");
        emit(bad);
        continue;
      }
      emit(client.Handle(*command));
      continue;
    }
    if (ended) {
      break;
    }
    client.Turn();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  client.Stop();
  std::cout.flush();
  // The stdin thread may still be blocked reading: leave without joining it.
  std::_Exit(0);
}
