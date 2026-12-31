#include "StoreWarningGate.h"

namespace pp::node::store {

StoreWarningGate::Verdict StoreWarningGate::Take(const int64_t now_ms) {
  const std::lock_guard<std::mutex> lock(mu_);
  if (!warned_ || now_ms - last_ms_ >= gap_ms_) {
    const Verdict verdict{.warn = true, .held = held_};
    warned_ = true;
    last_ms_ = now_ms;
    held_ = 0;
    return verdict;
  }
  ++held_;
  return Verdict{};
}

} // namespace pp::node::store
