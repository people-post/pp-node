#include "app/NodeChild.h"

#include "core/error/AppError.h"

#include <array>
#include <cerrno>
#include <cstdlib>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <utility>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#else
#include <csignal>
#include <poll.h>
#include <pthread.h>
#include <unistd.h>
#endif

namespace pp::node {
namespace {

enum class PipeWay { kRead, kWrite };

/**
 * Whether a failed read or write on `fd` is only "not now": the end is non-blocking (a parent may hand one) and has
 * nothing to read, or no room, at this moment. Then it waits until the end is ready that `way` (or the other side is
 * gone, which the next call says) and says so; neither end of file nor a lasting error.
 */
bool WaitedOnNonBlocking(const int fd, const PipeWay way) {
#if defined(_WIN32)
  (void)fd;
  (void)way;
  return false; // an anonymous pipe's end is blocking there
#else
  if (errno != EAGAIN && errno != EWOULDBLOCK) {
    return false;
  }
  pollfd ready{fd, static_cast<short>(way == PipeWay::kRead ? POLLIN : POLLOUT), 0};
  while (::poll(&ready, 1, -1) < 0 && errno == EINTR) {
  }
  return true;
#endif
}

} // namespace

void WatchParentPipe(const int fd, std::function<void()> ended, const std::chrono::milliseconds bound,
                     std::function<void()> overdue) {
  std::thread([fd, ended = std::move(ended), bound, overdue = std::move(overdue)]() {
    std::array<char, 256> buffer{};
    for (;;) {
#if defined(_WIN32)
      const int got = ::_read(fd, buffer.data(), static_cast<unsigned int>(buffer.size()));
#else
      const ssize_t got = ::read(fd, buffer.data(), buffer.size());
#endif
      if (got < 0 && (errno == EINTR || WaitedOnNonBlocking(fd, PipeWay::kRead))) {
        continue;
      }
      if (got <= 0) {
        break;
      }
    }
    ended();
    if (overdue) {
      std::this_thread::sleep_for(bound);
      overdue();
    }
  }).detach();
}

struct ChildOutput::State {
  int fd = -1;
  std::mutex mu;
  std::condition_variable changed;
  std::optional<std::string> pending;
  bool writing = false;
  bool closed = false;
  bool stop = false;
};

namespace {

/** All of `text` to `fd`; false when a write fails (the reader is gone). */
bool WriteAll(const int fd, const std::string& text) {
  size_t done = 0;
  while (done < text.size()) {
#if defined(_WIN32)
    const int wrote = ::_write(fd, text.data() + done, static_cast<unsigned int>(text.size() - done));
#else
    const ssize_t wrote = ::write(fd, text.data() + done, text.size() - done);
#endif
    if (wrote < 0 && (errno == EINTR || WaitedOnNonBlocking(fd, PipeWay::kWrite))) {
      continue;
    }
    if (wrote <= 0) {
      return false;
    }
    done += static_cast<size_t>(wrote);
  }
  return true;
}

void WriteLines(const std::shared_ptr<ChildOutput::State>& state) {
#if !defined(_WIN32)
  // A write to a pipe whose reader is gone fails with EPIPE in place of SIGPIPE ending the process. On Linux the signal
  // goes to this thread, so blocking it here is enough; on macOS it goes to the process, which ignores it (--child).
  sigset_t pipe_signal;
  sigemptyset(&pipe_signal);
  sigaddset(&pipe_signal, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &pipe_signal, nullptr);
#endif
  std::unique_lock<std::mutex> lock(state->mu);
  for (;;) {
    state->changed.wait(lock, [&] { return state->pending.has_value() || state->stop; });
    if (!state->pending) {
      return; // stopped
    }
    std::string line = std::move(*state->pending) + "\n";
    state->pending.reset();
    state->writing = true;
    lock.unlock();
    const bool wrote = WriteAll(state->fd, line);
    lock.lock();
    state->writing = false;
    if (!wrote) {
      state->closed = true;
      state->pending.reset();
    }
    state->changed.notify_all();
    if (state->closed) {
      return;
    }
  }
}

} // namespace

ChildOutput::ChildOutput(const int fd) : state_(std::make_shared<State>()) {
  state_->fd = fd;
#if defined(_WIN32)
  ::_setmode(fd, _O_BINARY); // each line ends in "\n" alone, as on the other systems
#endif
  std::thread([state = state_]() { WriteLines(state); }).detach();
}

ChildOutput::~ChildOutput() {
  const std::lock_guard<std::mutex> lock(state_->mu);
  state_->stop = true;
  state_->changed.notify_all();
}

void ChildOutput::Put(std::string line) {
  const std::lock_guard<std::mutex> lock(state_->mu);
  if (state_->closed) {
    return;
  }
  state_->pending = std::move(line);
  state_->changed.notify_all();
}

bool ChildOutput::Drain(const std::chrono::milliseconds within) {
  std::unique_lock<std::mutex> lock(state_->mu);
  return state_->changed.wait_for(lock, within,
                                  [&] { return state_->closed || (!state_->pending && !state_->writing); });
}

bool ChildOutput::Closed() const {
  const std::lock_guard<std::mutex> lock(state_->mu);
  return state_->closed;
}

std::string ChildClaimCodeLine(const ChildClaimCode& claim) {
  Object line;
  line.set("claim_code", claim.code);
  line.set("ends_at_ms", claim.ends_at_ms);
  return DumpJson(line);
}

ChildClaimCodeLines::ChildClaimCodeLines(Read read, Put put) : read_(std::move(read)), put_(std::move(put)) {}

bool ChildClaimCodeLines::Poll() {
  std::optional<ChildClaimCode> now = read_();
  if (!now || now == put_code_) {
    return false;
  }
  put_(ChildClaimCodeLine(*now));
  put_code_ = std::move(now);
  return true;
}

namespace {

/** The category of a marked refusal ("node" in ASCII); the code is the NodeStartRefusal. */
constexpr int32_t kStartRefusalCategory = 0x6e6f6465;

} // namespace

const char* NodeStartRefusalName(const NodeStartRefusal refusal) {
  switch (refusal) {
    case NodeStartRefusal::kUsage:
      return "usage";
    case NodeStartRefusal::kConfig:
      return "config";
    case NodeStartRefusal::kInUse:
      return "in_use";
    case NodeStartRefusal::kPin:
      return "pin";
    case NodeStartRefusal::kStatusPort:
      return "status_port";
    case NodeStartRefusal::kStart:
      break;
  }
  return "start";
}

Error MarkStartRefusal(const NodeStartRefusal refusal, Error error) {
  error.category = kStartRefusalCategory;
  error.code = static_cast<int32_t>(refusal);
  return error;
}

bool IsWrongPinError(const Error& error) {
  return core::AppError::CategoryOf(error) == core::ErrorCategory::Pin &&
         error.code == static_cast<int32_t>(core::Err::Pin::Generic);
}

NodeStartRefusal StartRefusalOf(const Error& error) {
  if (error.category != kStartRefusalCategory || error.code <= static_cast<int32_t>(NodeStartRefusal::kStart) ||
      error.code > static_cast<int32_t>(NodeStartRefusal::kStatusPort)) {
    return NodeStartRefusal::kStart;
  }
  return static_cast<NodeStartRefusal>(error.code);
}

std::string ChildRefusalLine(const NodeStartRefusal refusal, const std::string& message) {
  Object line;
  line.set("error", std::string(NodeStartRefusalName(refusal)));
  line.set("message", message);
  return DumpJson(line);
}

void EndOverdueStop() {
  std::thread([] {
    static constexpr char kLine[] =
        "pp-node: its stop did not end within the bound after its standard input ended (--child): ending now\n";
#if defined(_WIN32)
    (void)::_write(2, kLine, static_cast<unsigned int>(sizeof(kLine) - 1));
#else
    (void)!::write(2, kLine, sizeof(kLine) - 1);
#endif
  }).detach();
  std::this_thread::sleep_for(std::chrono::milliseconds(200)); // the line's chance; a write that waits is left behind
  std::_Exit(kChildOverdueExitCode);
}

} // namespace pp::node
