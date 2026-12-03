#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace pp::node::relay {

/**
 * Runs a task every `interval` on a thread of its own until Stop (or destruction): a relay's and its services' upkeep
 * (expiring what is past its time). The task runs off the mesh's IO lane, so it may use its store.
 */
class Periodic {
public:
  Periodic() = default;
  ~Periodic() { Stop(); }
  Periodic(const Periodic&) = delete;
  Periodic& operator=(const Periodic&) = delete;

  void Start(std::chrono::milliseconds interval, std::function<void()> task) {
    Stop();
    {
      const std::lock_guard<std::mutex> lock(mu_);
      stopping_ = false;
    }
    thread_ = std::thread([this, interval, task = std::move(task)]() {
      std::unique_lock<std::mutex> lock(mu_);
      while (!cv_.wait_for(lock, interval, [this] { return stopping_; })) {
        lock.unlock();
        task();
        lock.lock();
      }
    });
  }

  /** Stops, waiting for a running task. Idempotent. */
  void Stop() {
    {
      const std::lock_guard<std::mutex> lock(mu_);
      stopping_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) {
      thread_.join();
    }
  }

private:
  std::mutex mu_;
  std::condition_variable cv_;
  bool stopping_ = true;
  std::thread thread_;
};

} // namespace pp::node::relay
