#pragma once

#include <cstdint>
#include <mutex>

namespace pp::node::store {

/**
 * How often a warning whose rate the peers set is written (the store's own failure, met once per transfer a peer
 * starts): the first at once, then at most one per `gap_ms`, each telling how many were written at debug since the
 * last. A failure that lasts writes a warning a minute, not one per transfer, onto a disk that may be the trouble.
 * Safe from any thread.
 */
class StoreWarningGate {
public:
  explicit StoreWarningGate(int64_t gap_ms = 60'000) : gap_ms_(gap_ms) {}

  struct Verdict {
    /** Write this one as a warning; else at debug. */
    bool warn = false;
    /** With `warn`: how many were written at debug since the last warning. */
    uint64_t held = 0;
  };

  /** One more at `now_ms` (a monotonic clock's milliseconds). */
  Verdict Take(int64_t now_ms);

private:
  std::mutex mu_;
  const int64_t gap_ms_;
  bool warned_ = false;
  int64_t last_ms_ = 0;
  uint64_t held_ = 0;
};

} // namespace pp::node::store
