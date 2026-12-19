#pragma once

#include "node/relay/RelayRegistrations.h"
#include "node/relay/RelayStanding.h"
#include "node/store/BlobFiles.h"
#include "node/store/StoreDb.h"

#include "amp/L3/ChannelPolicy.h"
#include "amp/link/AmpGuest.h"
#include "amp/link/LinkIdentity.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::store {
using namespace ::pp::core;

/**
 * The store's bytes on `/pp/relay-store/1.0.0` (pp-specs contracts/relay/STORE.md § The bytes; projects/store ST008,
 * ST009, ST012): Amp's Bulk class, one held channel per transfer. A channel's first message opens a `put` or a `get`;
 * a signed open is checked as a signed call (the signature; the standing, `not_registered`; then the link: only a
 * direct or punched one, else `store_unavailable` `relayed`; then the blob), the unsigned `get` reads only a blob
 * anyone may read. Then chunks, each checked against the id: a put's as it lands (written and synced before it is
 * answered), a get's before it is sent. Every message the endpoint sends is a relay protocol answer, but a chunk's
 * bytes; a refusal naming a chunk leaves the channel open, any other ends the transfer.
 *
 * A channel's messages are handled one at a time, in order, on a worker (they read and write the disk); sends go
 * through the io lane. Thread-safe: Start and Stop from one thread, before the mesh stops.
 */
class StoreEndpoint {
public:
  struct Deps {
    std::shared_ptr<StoreDb> db;
    std::shared_ptr<BlobFiles> files;
    relay::RelayRegistrations registrations;
    /** The relay role's word on an account (RelayService::StandingOf). */
    std::function<relay::RelayStanding(const std::string& account_id)> standing;
    /** The relay's PeerId: the audience of signed opens. */
    std::string audience;
    std::optional<std::string> owner;
    /** Whether a channel's link is direct or punched (ST012); empty: asks the guest (DirectLink). */
    std::function<bool(pp::amp::LinkHandle link)> direct;
    /** Epoch milliseconds; empty: the store's clock. */
    std::function<int64_t()> clock;
  };

  explicit StoreEndpoint(Deps deps);
  /** Stops. */
  ~StoreEndpoint();
  StoreEndpoint(const StoreEndpoint&) = delete;
  StoreEndpoint& operator=(const StoreEndpoint&) = delete;

  /**
   * Serves `/pp/relay-store/1.0.0` on `guest`'s node. `run_work` runs a channel's handling (a host's workers); empty:
   * on the io lane. An error when another port serves the protocol.
   */
  Roe<void> Start(pp::amp::AmpGuest guest, std::function<void(std::function<void()>)> run_work = {});
  /** Stops serving and closes the open transfers. Idempotent. */
  void Stop();
  bool Serving() const;

  /** Transfers open now. */
  size_t Transfers() const;

  /** The channels' policy: Bulk, held (`read_once` off), an 8 s wait for each next message (STORE.md § Timeouts). */
  static pp::amp::ChannelPolicy Policy();
  /** Whether `link` is direct or punched, not relayed through another node, as the guest sees it now; gone: false. */
  static bool DirectLink(const pp::amp::AmpGuest& guest, pp::amp::LinkHandle link);

  /**
   * Open transfers a peer may have, and all peers together. A transfer may hold a window of chunks waiting (about
   * 4 MiB), so these bound the memory transfers take on a small node.
   */
  static constexpr size_t kMaxTransfersPerPeer = 4;
  static constexpr size_t kMaxTransfers = 32;

  struct State;

private:
  std::shared_ptr<State> state_;
};

} // namespace pp::node::store
