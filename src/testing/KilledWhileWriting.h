#pragma once

/**
 * Tests only: a process ended in the middle of its writes, as a stop past its bound ends the node under --child
 * (std::_Exit from another thread; docs/CHILD.md) and as a kill does. Neither runs a destructor or a flush; what the
 * writes left on disk is what the next start reads. POSIX only (the tests that use it skip on Windows).
 */

#if !defined(_WIN32)

#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <functional>
#include <thread>

namespace pp::node::testing {

/**
 * Runs `write_forever` in a child process and kills it `after` its start. True when the kill ended it, that is when it
 * was still writing; false when it ended on its own (`write_forever` returned or failed) or could not be started.
 */
inline bool KilledWhileWriting(const std::function<void()>& write_forever, const std::chrono::milliseconds after) {
  const pid_t child = ::fork();
  if (child < 0) {
    return false;
  }
  if (child == 0) {
    write_forever();
    ::_exit(2);
  }
  std::this_thread::sleep_for(after);
  ::kill(child, SIGKILL);
  int status = 0;
  while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
  }
  return WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL;
}

} // namespace pp::node::testing

#endif
