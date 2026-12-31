# The node as a parent process's child (`--child`)

A program can run the node as its child: it starts `pp-node-plus --child`, the node lives until the program closes its
end of a pipe, and the program reads the node's claim code from the node's output. Without `--child` none of this
applies: the node reads nothing from its standard input and prints nothing on its standard output while it runs.

## What the parent gives

As for any start (docs/CONFIGURATION.md): `--config`, `--profile` and `--status-addr` on the command line; the PIN in
`PP_PIN` (or the kept PIN file) and the status token in `PP_NODE_STATUS_TOKEN`. A command line can be read by the
computer's other users, so `--child` refuses `--pin` and `--status-token` (`usage`). `--child` goes with a plain run
only: it does not go with `--status`, and `--third-party-notices` and the `operator` commands print plain text on
standard output whatever the flags.

## Standard input: the node's life

The node reads its standard input only to see it end. At end of file, or a read error, it stops as on SIGTERM: a clean
stop, exit code 0. End of file comes when the parent closes its end of the pipe, or ends and the system closes it; the
same on Linux, macOS and Windows.

- End of file comes only when every copy of the pipe's write end is closed: a parent keeps its end out of its other
  children (close-on-exec on Linux and macOS, not inheritable on Windows), or the node never sees it.
- What the parent writes is read and thrown away: nothing written is acted on.
- A non-blocking end is fine: having nothing to read for now is not its end.
- The stop is bounded: if the node has not ended 20 seconds after its input's end, counted from that end whether or not
  its start is done, it ends then, with exit code 3 and the line `pp-node: its stop did not end within the bound …` on
  standard error when that can still be written. Its data folder is then free for the next start. Nothing the node keeps
  is lost: its files are written whole or not at all, and its stores survive a kill.
- An input already at its end (`/dev/null`, or a service that starts the node with `--child` and no pipe) stops the node
  as soon as its start is done. Its log on standard error says why: `pp-node stopping: its standard input ended`. That is
  not a crash.

## Standard output: lines for the parent

The node's log stays on standard error. Standard output carries only JSON objects, one to a line, each written whole at
once. A reader skips keys and lines it does not know: keys and kinds of line may be added later.

**The claim code**, while the relay can be claimed (CLAIM.md in pp-specs):

```json
{"claim_code":"<CLAIM.md's text form>","ends_at_ms":1798661806000}
```

- Written once the relay has started, and again whenever the code changes: a new secret when the last one's 30 minutes
  end (`ends_at_ms`, Unix ms on this computer's clock), or other addresses or relays in the code. The newest line is the
  one to use.
- Once a claim takes, no more claim lines come. No line says it was claimed: the parent learns that from the claim
  call's own answer, or from `/status` (the owner) on a later start.

**A start refused**, the last line before the node exits with a code other than 0:

```json
{"error":"<kind>","message":"<what the log says>"}
```

| Kind | What the person can do |
|---|---|
| `usage` | An argument or value the node does not take: the parent's own mistake |
| `config` | The config file, or a setting, cannot be read or is not valid |
| `in_use` | Another node runs on the same data folder: stop it first |
| `pin` | No PIN given, or a PIN the node's data does not open with. The vault cannot tell a wrong PIN from a damaged vault body, so a damaged body reads as `pin` too; only a vault whose header cannot be read is `start` |
| `status_port` | The status server could not start: its port taken, or an address it cannot bind |
| `start` | Any other failure; `message` says which |

A node that stops for any other reason after its start (a signal, its input's end, a service failing) writes no line:
its exit code and its log say why.

## A parent that does not read

The output is written on a thread of its own. A parent that stops reading never holds the node: a line not written yet
is replaced by a newer one, and the node runs on. A parent that closes its read end stops the lines (on Linux and macOS
the write fails in place of ending the process); the node still stops only when its standard input ends. A non-blocking
output that is full for a moment is not closed: the line goes out once there is room.

## Standard error: the parent drains it

The log is written to standard error as it happens, from the thread that logs, and that write waits while there is no
room. A parent that pipes standard error and does not read it stalls the node's threads once the pipe fills; then its
input's end stops it only at the bound (exit code 3). The parent reads standard error, or sends it to a file or the
null device.

The parent keeps its read ends of the node's output and standard error out of its other children, as it does the
input's write end: a child that holds a read end and never reads keeps the pipe open, and the node's writes wait.
