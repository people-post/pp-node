#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include "common/Error.h"
#include "node/Names.h"

namespace pp::node {

/**
 * The node as a parent process's child (`--child`, docs/CHILD.md): the parent owns the node's life and reads its claim
 * code. The node reads its standard input only to see it end, and stops then; its standard output carries only the
 * lines below, one JSON object each; its log stays on standard error.
 */

/**
 * Reads the file descriptor `fd` (0, standard input) on a thread of its own and calls `ended` once at end of file or a
 * read error: the parent closed its end of the pipe, or ended and the system closed it. What it reads is thrown away:
 * nothing a parent writes is acted on. It reads the descriptor itself, never through stdio, whose lock on the stream
 * would hold the process's exit while the read waits. The thread is detached, since a read that never ends must not
 * hold the node's own stop; `ended` must stay callable until the process ends.
 *
 * `overdue`, when given, runs on the same thread `bound` after `ended` returned, unless the process ended first: what a
 * stop that has not finished by then does (under `--child`, EndOverdueStop).
 */
void WatchParentPipe(int fd, std::function<void()> ended, std::chrono::milliseconds bound = {},
                     std::function<void()> overdue = {});

/** How long a stop after the input's end may take under `--child` before EndOverdueStop ends the process. */
inline constexpr std::chrono::seconds kChildStopBound{20};
/** The exit code of a process EndOverdueStop ended (docs/CHILD.md). */
inline constexpr int kChildOverdueExitCode = 3;

/**
 * Ends the process at once with kChildOverdueExitCode, its stop unfinished: the data folder's lock goes with it, so the
 * parent's next start is not refused as `in_use`. It tries one line on standard error first, from a thread of its own
 * and without waiting on it (a standard error nobody reads may be what held the stop). What the node keeps survives
 * this: its files are written whole or not at all, and its stores are databases that survive a kill.
 */
[[noreturn]] void EndOverdueStop();

/**
 * The child's standard output, written on a thread of its own so that a parent that does not read (a full pipe) never
 * holds the node: Put returns at once, and a line not written yet is replaced by a newer one (the newest line is the
 * one a parent uses). One slot serves every line: right while the claim code is the only line a running node
 * writes (a refusal is the last line, before the exit). A second kind of line written while the node runs needs the
 * newest kept per kind, or one kind's line would drop the other's. Each line goes out whole, at once (no buffer between). Once a write fails (the parent closed its
 * end), nothing more is written; the node runs on, and stops by WatchParentPipe's rule only. Such a write fails with
 * EPIPE in place of SIGPIPE ending the process when the process ignores SIGPIPE, as pp-node does under `--child`: on
 * macOS a write raises it for the whole process. On Linux it goes to the writing thread, which blocks it as well.
 */
class ChildOutput {
public:
  /** Writes to the file descriptor `fd` (1, standard output). */
  explicit ChildOutput(int fd);
  ChildOutput(const ChildOutput&) = delete;
  ChildOutput& operator=(const ChildOutput&) = delete;
  /** Leaves the thread to end on its own: it may be in a write that never returns. */
  ~ChildOutput();

  /** `line` (without its end) to be written, in place of any line not written yet. */
  void Put(std::string line);
  /** Waits up to `within` for the lines put so far to be written, or for a write to fail; true when none is left. */
  bool Drain(std::chrono::milliseconds within);
  /** A write failed: nothing more is written. */
  bool Closed() const;

  struct State;

private:
  std::shared_ptr<State> state_;
};

/** A claim code while the relay can be claimed: CLAIM.md's text form and when its secret ends (Unix ms). */
struct ChildClaimCode {
  std::string code;
  int64_t ends_at_ms = 0;

  bool operator==(const ChildClaimCode&) const = default;
};

/** `{"claim_code":"<code>","ends_at_ms":<ms>}`, without the line's end. */
std::string ChildClaimCodeLine(const ChildClaimCode& claim);

/**
 * Puts the claim code as a ChildClaimCodeLine when it is new or changed: at the first Poll that has one, and after that
 * whenever the secret is new (its 30 minutes passed, CLAIM.md) or the code names other addresses or relays. Nothing while
 * there is none: the relay not started yet, or claimed.
 */
class ChildClaimCodeLines {
public:
  using Read = std::function<std::optional<ChildClaimCode>()>;
  using Put = std::function<void(std::string)>;

  ChildClaimCodeLines(Read read, Put put);

  /** Reads the code and puts it when it changed; true when it put one. */
  bool Poll();

private:
  Read read_;
  Put put_;
  std::optional<ChildClaimCode> put_code_;
};

/**
 * Why the node did not start, for its parent to word: each of these the person can act on. `kStart` is any other
 * failure; the line's message says what it was.
 */
enum class NodeStartRefusal {
  kStart,      // "start"
  kUsage,      // "usage": an argument it does not take
  kConfig,     // "config": its config file or a setting unreadable or not valid
  kInUse,      // "in_use": another node runs on its data folder
  kPin,        // "pin": no PIN given, or one its vault refuses
  kStatusPort, // "status_port": its status server could not start (the port taken, or an address it cannot bind)
};

/** The refusal's name on the line. */
const char* NodeStartRefusalName(NodeStartRefusal refusal);

/** `error` marked as `refusal`, its message kept. */
Error MarkStartRefusal(NodeStartRefusal refusal, Error error);

/**
 * The vault's own "this PIN does not open it" (pp-cpp-core's Err::Pin::Generic), the one unlock error that is the PIN's:
 * a vault it cannot read, a bad header or a key derivation that failed are not (they are kStart, with their message).
 */
bool IsWrongPinError(const Error& error);

/** The refusal an error was marked with; kStart when it was not marked. */
NodeStartRefusal StartRefusalOf(const Error& error);

/** `{"error":"<name>","message":"<message>"}`, without the line's end. */
std::string ChildRefusalLine(NodeStartRefusal refusal, const std::string& message);

} // namespace pp::node
