#include "app/NodeChild.h"

#include "core/error/AppError.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <unistd.h>

namespace pp::node {
namespace {

using namespace std::chrono_literals;

/** A flag a thread sets, waited for with a bound. */
struct Flag {
  std::mutex mu;
  std::condition_variable set_cv;
  bool set = false;

  void Set() {
    const std::lock_guard<std::mutex> lock(mu);
    set = true;
    set_cv.notify_all();
  }
  bool WaitFor(std::chrono::milliseconds within) {
    std::unique_lock<std::mutex> lock(mu);
    return set_cv.wait_for(lock, within, [&] { return set; });
  }
};

/**
 * The lines read from `fd` up to `last`, its end, or `within` (then what came so far): a test that waits on a line
 * fails by name instead of holding the run.
 */
std::vector<std::string> ReadLinesUntil(int fd, const std::string& last,
                                        const std::chrono::milliseconds within = std::chrono::seconds(10)) {
  const auto by = std::chrono::steady_clock::now() + within;
  std::vector<std::string> lines;
  std::string partial;
  char buffer[4096];
  for (;;) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(by - std::chrono::steady_clock::now());
    pollfd ready{fd, POLLIN, 0};
    if (left.count() <= 0 || ::poll(&ready, 1, static_cast<int>(left.count())) <= 0) {
      return lines;
    }
    const ssize_t got = ::read(fd, buffer, sizeof(buffer));
    if (got <= 0) {
      return lines;
    }
    partial.append(buffer, static_cast<size_t>(got));
    for (size_t end = partial.find('\n'); end != std::string::npos; end = partial.find('\n')) {
      lines.push_back(partial.substr(0, end));
      partial.erase(0, end + 1);
      if (lines.back() == last) {
        return lines;
      }
    }
  }
}

TEST(NodeChildTest, WhatTheParentWritesChangesNothingAndItsEndStopsTheWatch) {
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  auto ended = std::make_shared<Flag>();
  WatchParentPipe(fds[0], [ended] { ended->Set(); });

  const std::string said = "stop\nquit\n{\"stop\":true}\n";
  ASSERT_EQ(::write(fds[1], said.data(), said.size()), static_cast<ssize_t>(said.size()));
  EXPECT_FALSE(ended->WaitFor(300ms)) << "bytes from the parent are thrown away, not read as a stop";

  ::close(fds[1]);
  ASSERT_TRUE(ended->WaitFor(5s)) << "the parent's end of the pipe closed";
  ::close(fds[0]); // the watch has ended: nothing reads it any more
}

TEST(NodeChildTest, AnInputAlreadyAtItsEndStopsTheWatchAtOnce) {
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  ::close(fds[1]);
  auto ended = std::make_shared<Flag>();
  WatchParentPipe(fds[0], [ended] { ended->Set(); });
  ASSERT_TRUE(ended->WaitFor(5s));
  ::close(fds[0]);
}

// A parent may hand a non-blocking end: nothing to read for now is neither its end nor an error.
TEST(NodeChildTest, ANonBlockingInputWithNothingToReadIsNotItsEnd) {
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  ASSERT_EQ(::fcntl(fds[0], F_SETFL, ::fcntl(fds[0], F_GETFL) | O_NONBLOCK), 0);
  auto ended = std::make_shared<Flag>();
  WatchParentPipe(fds[0], [ended] { ended->Set(); });
  EXPECT_FALSE(ended->WaitFor(300ms)) << "an empty non-blocking end is not the parent gone";
  ASSERT_EQ(::write(fds[1], "x\n", 2), 2);
  EXPECT_FALSE(ended->WaitFor(300ms)) << "read and thrown away, then waiting again";
  ::close(fds[1]);
  ASSERT_TRUE(ended->WaitFor(5s)) << "its end is still its end";
  ::close(fds[0]);
}

// Under --child a stop is bounded: `overdue` runs `bound` after the input's end, not before.
TEST(NodeChildTest, AStopPastItsBoundIsOverdue) {
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  auto ended = std::make_shared<Flag>();
  auto overdue = std::make_shared<Flag>();
  WatchParentPipe(fds[0], [ended] { ended->Set(); }, 600ms, [overdue] { overdue->Set(); });
  EXPECT_FALSE(overdue->WaitFor(300ms)) << "the input has not ended";
  const auto closed_at = std::chrono::steady_clock::now();
  ::close(fds[1]);
  ASSERT_TRUE(ended->WaitFor(5s));
  EXPECT_FALSE(overdue->WaitFor(300ms)) << "not before its bound";
  ASSERT_TRUE(overdue->WaitFor(5s));
  EXPECT_GE(std::chrono::steady_clock::now() - closed_at, 600ms);
  ::close(fds[0]);
}

// What an overdue stop does: the process ends at once with its own code, and says why on standard error.
TEST(NodeChildTest, AnOverdueStopEndsTheProcessWithItsCode) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_EXIT(EndOverdueStop(), ::testing::ExitedWithCode(kChildOverdueExitCode), "did not end within the bound");
}

TEST(NodeChildTest, EachLineGoesOutWholeAndAtOnce) {
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  ChildOutput out(fds[1]);
  out.Put("{\"a\":1}");
  ASSERT_TRUE(out.Drain(5s));
  out.Put("{\"b\":2}");
  ASSERT_TRUE(out.Drain(5s));
  EXPECT_EQ(ReadLinesUntil(fds[0], "{\"b\":2}"), (std::vector<std::string>{"{\"a\":1}", "{\"b\":2}"}));
  EXPECT_FALSE(out.Closed());
  ::close(fds[0]);
  ::close(fds[1]);
}

TEST(NodeChildTest, AParentGoneFromTheOutputNeitherEndsNorHoldsTheNode) {
  // As pp-node runs under --child: SIGPIPE ignored. On macOS a failed write raises it for the whole process, so the
  // writing thread's block alone would leave this test's other threads to take it.
  const auto previous = std::signal(SIGPIPE, SIG_IGN);
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  ::close(fds[0]); // the parent closed only its read end
  ChildOutput out(fds[1]);
  out.Put("{\"claim_code\":\"x\",\"ends_at_ms\":1}");
  EXPECT_TRUE(out.Drain(5s));
  EXPECT_TRUE(out.Closed()) << "the write failed with EPIPE: this process is still here";
  const auto before = std::chrono::steady_clock::now();
  out.Put("{\"claim_code\":\"y\",\"ends_at_ms\":2}");
  EXPECT_TRUE(out.Drain(5s));
  EXPECT_LT(std::chrono::steady_clock::now() - before, 1s) << "nothing more is written once closed";
  ::close(fds[1]);
  std::signal(SIGPIPE, previous);
}

/**
 * Fills the pipe's buffer through `fd` with whole `{"fill":…}` lines, until one more would not fit. Each line is at
 * most PIPE_BUF bytes (512 on macOS, 4096 on Linux), so it is written whole or not at all: a longer one may be written
 * in part, and a part of a line left in the pipe would join the next line written.
 */
void FillPipe(int fd) {
  const int flags = ::fcntl(fd, F_GETFL);
  ASSERT_EQ(::fcntl(fd, F_SETFL, flags | O_NONBLOCK), 0);
  const std::string line = "{\"fill\":\"" + std::string(PIPE_BUF - 12, 'f') + "\"}\n";
  static_assert(PIPE_BUF >= 512);
  while (::write(fd, line.data(), line.size()) == static_cast<ssize_t>(line.size())) {
  }
  ASSERT_EQ(::fcntl(fd, F_SETFL, flags), 0);
}

// A non-blocking output with no room for now is not a closed one: the line goes out once the parent reads. Fifty
// rounds of full-then-emptied, each with its own limit, so that a line that does not come fails its round by name.
TEST(NodeChildTest, ANonBlockingOutputFullForAMomentStillGetsItsLine) {
  // As pp-node runs under --child: SIGPIPE ignored. A failed round closes the read end under its writer (on macOS a
  // failed write raises it for the whole process).
  struct IgnoreSigpipe {
    void (*previous)(int) = std::signal(SIGPIPE, SIG_IGN);
    ~IgnoreSigpipe() { std::signal(SIGPIPE, previous); }
  } ignore_sigpipe;
  for (int round = 0; round < 50 && !::testing::Test::HasFailure(); ++round) {
    SCOPED_TRACE("round " + std::to_string(round));
    int fds[2];
    ASSERT_EQ(::pipe(fds), 0);
    FillPipe(fds[1]);
    ASSERT_EQ(::fcntl(fds[1], F_SETFL, ::fcntl(fds[1], F_GETFL) | O_NONBLOCK), 0);
    while (::write(fds[1], "\n", 1) == 1) { // the last bytes of room, as empty lines
    }
    {
      ChildOutput out(fds[1]);
      const std::string line = "{\"round\":" + std::to_string(round) + "}";
      out.Put(line);
      EXPECT_FALSE(out.Drain(round == 0 ? 300ms : 20ms)) << "no room yet";
      EXPECT_FALSE(out.Closed()) << "no room for now is not the reader gone";
      const std::vector<std::string> lines = ReadLinesUntil(fds[0], line, 5s);
      const bool came = !lines.empty() && lines.back() == line;
      EXPECT_TRUE(came)
          << "the line did not come out whole, as a line of its own, within 5 s of the pipe being emptied";
      ::close(fds[0]); // in a failed round this wakes the writer (EPIPE) before its end is closed below
      EXPECT_TRUE(out.Drain(came ? 5s : 1s));
      if (came) {
        EXPECT_FALSE(out.Closed());
      }
    }
    ::close(fds[1]);
  }
}

TEST(NodeChildTest, AParentThatDoesNotReadNeverHoldsAPutAndGetsTheNewestLine) {
  int fds[2];
  ASSERT_EQ(::pipe(fds), 0);
  FillPipe(fds[1]); // the parent has read nothing: the pipe is full before the first line
  ChildOutput out(fds[1]);
  const std::string pad(10000, 'p');
  const auto before = std::chrono::steady_clock::now();
  for (int i = 0; i < 1000; ++i) {
    out.Put("{\"n\":" + std::to_string(i) + ",\"pad\":\"" + pad + "\"}");
  }
  EXPECT_LT(std::chrono::steady_clock::now() - before, 1s) << "Put never waits on the pipe";
  EXPECT_FALSE(out.Drain(200ms)) << "the pipe is full: a line is still on its way";

  const std::string last = "{\"n\":999,\"pad\":\"" + pad + "\"}";
  const std::vector<std::string> lines = ReadLinesUntil(fds[0], last);
  ASSERT_FALSE(lines.empty());
  EXPECT_EQ(lines.back(), last) << "the newest line comes last";
  EXPECT_LT(lines.size(), 1000u) << "lines not written yet were replaced by newer ones";
  int64_t previous = -1;
  for (const std::string& line : lines) {
    if (line.rfind("{\"fill\"", 0) == 0) {
      continue; // what filled the pipe
    }
    const auto parsed = TryParseObject(line);
    ASSERT_TRUE(parsed) << "a whole line: " << line.substr(0, 40);
    const int64_t n = ObjectInt64(*parsed, "n").value_or(-1);
    EXPECT_GT(n, previous);
    previous = n;
  }
  EXPECT_TRUE(out.Drain(5s));
  ::close(fds[0]);
  ::close(fds[1]);
}

TEST(NodeChildTest, TheClaimCodeIsPutWhenNewOrChangedAndNotWhileThereIsNone) {
  std::optional<ChildClaimCode> code;
  std::vector<std::string> put;
  ChildClaimCodeLines lines([&] { return code; }, [&](std::string line) { put.push_back(std::move(line)); });

  EXPECT_FALSE(lines.Poll()) << "no code yet: the relay not started";
  code = ChildClaimCode{"ppc1-first", 1000};
  EXPECT_TRUE(lines.Poll());
  EXPECT_FALSE(lines.Poll()) << "the same code: no second line";
  code = ChildClaimCode{"ppc1-second", 2000}; // a new secret after its 30 minutes
  EXPECT_TRUE(lines.Poll());
  code = ChildClaimCode{"ppc1-second-other-addresses", 2000};
  EXPECT_TRUE(lines.Poll());
  code.reset(); // claimed
  EXPECT_FALSE(lines.Poll());
  EXPECT_FALSE(lines.Poll());

  ASSERT_EQ(put.size(), 3u);
  const auto first = TryParseObject(put[0]);
  ASSERT_TRUE(first);
  EXPECT_EQ(first->getString("claim_code").value_or(""), "ppc1-first");
  EXPECT_EQ(ObjectInt64(*first, "ends_at_ms").value_or(0), 1000);
  EXPECT_EQ(put[0].find('\n'), std::string::npos);
}

TEST(NodeChildTest, ARefusalKeepsItsKindThroughAnErrorAndSaysItOnALine) {
  for (const NodeStartRefusal refusal : {NodeStartRefusal::kUsage, NodeStartRefusal::kConfig, NodeStartRefusal::kInUse,
                                         NodeStartRefusal::kPin, NodeStartRefusal::kStatusPort}) {
    const Error marked = MarkStartRefusal(refusal, Error("why"));
    EXPECT_EQ(StartRefusalOf(marked), refusal);
    EXPECT_EQ(marked.message, "why");
  }
  EXPECT_EQ(StartRefusalOf(Error("anything else")), NodeStartRefusal::kStart);
  EXPECT_EQ(StartRefusalOf(Error::Make(7, 3, "another layer's")), NodeStartRefusal::kStart);

  const auto line = TryParseObject(ChildRefusalLine(NodeStartRefusal::kInUse, "another pp-node is running on \"x\""));
  ASSERT_TRUE(line);
  EXPECT_EQ(line->getString("error").value_or(""), "in_use");
  EXPECT_EQ(line->getString("message").value_or(""), "another pp-node is running on \"x\"");
  EXPECT_EQ(std::string(NodeStartRefusalName(NodeStartRefusal::kStart)), "start");
  EXPECT_EQ(std::string(NodeStartRefusalName(NodeStartRefusal::kStatusPort)), "status_port");
}

TEST(NodeChildTest, OnlyTheVaultsWrongPinIsAPinRefusal) {
  EXPECT_TRUE(IsWrongPinError(core::AppError::Pin(core::Err::Pin::Generic, "Incorrect PIN or corrupt vault")));
  EXPECT_FALSE(IsWrongPinError(Error("vault: cannot read /data/vault.bin"))) << "a vault it cannot read";
  EXPECT_FALSE(IsWrongPinError(core::AppError::Storage(core::Err::Storage::Generic, "vault: bad header")));
  EXPECT_FALSE(IsWrongPinError(core::AppError::Internal("key derivation failed: out of memory")));
}

} // namespace
} // namespace pp::node
