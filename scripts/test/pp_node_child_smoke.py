#!/usr/bin/env python3
"""The node as a parent process's child (docs/CHILD.md), run whole: pp-node-plus --child on a fresh data folder.

1. Every line on its standard output is a JSON object; a claim code line comes.
2. Bytes written to its standard input change nothing; closing it stops the node cleanly (exit 0, the log says why).
3. A second child on the same data folder refuses with an `in_use` line and a non-zero exit.
4. A child whose standard input is already at its end stops cleanly once its start is done.
5. SIGTERM stops a child cleanly while its standard input is still open.
6. --pin and --status-token are refused with --child (usage).
7. The same data with another PIN refuses with a `pin` line.
8. A status port already taken refuses with a `status_port` line; a config file that is not JSON, with `config`; a
   setting with a value it does not take, from the environment or the file, with `config`, the identity seed's
   among them.
9. A stop held by a standard error nobody reads ends at the bound (exit 3), and the next start on the same data runs.

Usage: pp_node_child_smoke.py <pp-node-plus>
"""

import fcntl
import json
import os
import secrets
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

START_S = 90
STOP_S = 30


def free_tcp_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def node_env(data_dir):
    env = dict(os.environ)
    env.update({
        "PP_PIN": "child-smoke-pin",
        "PP_NODE_DATA_DIR": data_dir,
        "PP_NODE_AMP_UDP_PORT": "0",
        "PP_NODE_STATUS_ADDR": f"127.0.0.1:{free_tcp_port()}",
        "PP_NODE_IDENTITY_SEED": secrets.token_hex(32),
        "PP_NODE_HELPERS": "none",
        "PP_NODE_LISTED": "0",
        "PP_NODE_CAP_DHT": "0",
        "PP_NODE_RELAY_ENABLED": "1",  # the claim code is the relay's
    })
    return env


class Child:
    """A child with its standard output read line by line on a thread, every line checked as JSON."""

    def __init__(self, binary, data_dir, stdin=subprocess.PIPE, env=None, args=()):
        self.env = env or node_env(data_dir)
        self.proc = subprocess.Popen([binary, "--child", *args], stdin=stdin, stdout=subprocess.PIPE,
                                     stderr=subprocess.PIPE, env=self.env)
        self.lines = []
        self.bad = []
        self.err = []
        self.changed = threading.Condition()
        self.out_done = False  # its output's end read: no more lines come
        threading.Thread(target=self._read_out, daemon=True).start()
        threading.Thread(target=self._read_err, daemon=True).start()

    def _read_out(self):
        for raw in self.proc.stdout:
            text = raw.decode("utf-8", "replace").rstrip("\n")
            with self.changed:
                try:
                    obj = json.loads(text)
                    if not isinstance(obj, dict):
                        raise ValueError("not an object")
                    self.lines.append(obj)
                except ValueError:
                    self.bad.append(text)
                self.changed.notify_all()
        with self.changed:
            self.out_done = True
            self.changed.notify_all()

    def _read_err(self):
        for raw in self.proc.stderr:
            self.err.append(raw.decode("utf-8", "replace"))

    def wait_line(self, key, within):
        deadline = time.monotonic() + within
        with self.changed:
            while True:
                for obj in self.lines:
                    if key in obj:
                        return obj
                left = deadline - time.monotonic()
                if left <= 0 or self.out_done:
                    return None  # no more lines: the reader took them all
                self.changed.wait(min(left, 0.5))

    def log(self):
        return "".join(self.err)

    def end(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait(timeout=STOP_S)


def fail(message, child=None):
    print(f"FAIL: {message}", file=sys.stderr)
    if child is not None:
        print("--- its log (tail) ---", file=sys.stderr)
        print("".join(child.err[-60:]), file=sys.stderr)
    sys.exit(1)


def main():
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    binary = sys.argv[1]
    with tempfile.TemporaryDirectory(prefix="pp-node-child-") as root:
        data_dir = os.path.join(root, "data")
        first = Child(binary, data_dir)
        try:
            claim = first.wait_line("claim_code", START_S)
            if claim is None:
                fail(f"no claim code line within {START_S} s (exit {first.proc.poll()})", first)
            if not claim["claim_code"] or not isinstance(claim.get("ends_at_ms"), int):
                fail(f"a claim line without its code or end: {claim}", first)
            print(f"claim line: ends_at_ms={claim['ends_at_ms']}")

            # 3. Another child on the same data folder.
            second = Child(binary, data_dir)
            try:
                second.proc.wait(timeout=START_S)
            except subprocess.TimeoutExpired:
                second.end()
                fail("a second child on the same data folder did not stop", second)
            refusal = second.wait_line("error", 5)
            if second.proc.returncode == 0 or refusal is None or refusal.get("error") != "in_use":
                fail(f"second child: exit {second.proc.returncode}, line {refusal}", second)
            if second.bad:
                fail(f"second child: lines that are not JSON objects: {second.bad[:3]}", second)
            print(f"second child refused: {refusal['error']} (exit {second.proc.returncode})")

            # 2. Bytes from the parent change nothing; its end stops the node.
            first.proc.stdin.write(b"stop\nquit\n{\"stop\":true}\n")
            first.proc.stdin.flush()
            time.sleep(2)
            if first.proc.poll() is not None:
                fail(f"the node stopped on bytes from its parent (exit {first.proc.returncode})", first)
            first.proc.stdin.close()
            try:
                code = first.proc.wait(timeout=STOP_S)
            except subprocess.TimeoutExpired:
                fail(f"the node did not stop within {STOP_S} s of its input's end", first)
            time.sleep(0.5)  # the readers take the last lines
            if code != 0:
                fail(f"exit {code} after its input's end", first)
            if "its standard input ended" not in first.log():
                fail("the log does not say why it stopped", first)
            if first.bad:
                fail(f"lines that are not JSON objects: {first.bad[:3]}", first)
            print(f"stopped at its input's end: exit 0, {len(first.lines)} line(s), all JSON")
        finally:
            first.end()

        # 7. The same data with another PIN: the vault's wrong PIN, kind `pin`.
        env = node_env(data_dir)
        env["PP_PIN"] = "not-the-child-smoke-pin"
        proc = subprocess.run([binary, "--child"], stdin=subprocess.PIPE, capture_output=True, env=env,
                              timeout=START_S)
        out = proc.stdout.decode("utf-8", "replace").splitlines()
        line = json.loads(out[-1]) if out else {}
        if proc.returncode == 0 or line.get("error") != "pin":
            print(proc.stderr.decode("utf-8", "replace")[-3000:], file=sys.stderr)
            fail(f"another PIN: exit {proc.returncode}, output {out}")
        print("another PIN: refused (pin)")

        # 4. An input already at its end.
        with open(os.devnull, "rb") as devnull:
            closed = Child(binary, os.path.join(root, "data-closed"), stdin=devnull)
            try:
                code = closed.proc.wait(timeout=START_S + STOP_S)
            except subprocess.TimeoutExpired:
                closed.end()
                fail("a child with its input at its end did not stop", closed)
            time.sleep(0.5)
            if code != 0 or "its standard input ended" not in closed.log() or closed.bad:
                fail(f"input at its end: exit {code}, bad lines {closed.bad[:3]}", closed)
            print("input at its end at the start: stopped cleanly")

        # 6. Secrets on the command line, which the computer's other users can read: refused.
        for flag in ("--pin", "--status-token"):
            env = node_env(os.path.join(root, "data-flag"))
            proc = subprocess.run([binary, "--child", flag, "x"], stdin=subprocess.DEVNULL, capture_output=True,
                                  env=env, timeout=STOP_S)
            out = proc.stdout.decode("utf-8", "replace").splitlines()
            line = json.loads(out[-1]) if out else {}
            if proc.returncode == 0 or line.get("error") != "usage" or len(out) != 1:
                print(proc.stderr.decode("utf-8", "replace"), file=sys.stderr)
                fail(f"--child {flag}: exit {proc.returncode}, output {out}")
            print(f"--child {flag}: refused (usage)")

        # 8. A status port taken, and a config file that cannot be read: each its own kind.
        def refused_kind(args, env):
            # Its input stays open: a node whose input ends stops before its status server starts.
            child = Child(binary, None, env=env, args=args)
            try:
                child.proc.wait(timeout=START_S)
            except subprocess.TimeoutExpired:
                child.end()
                fail(f"--child {args}: not refused within {START_S} s", child)
            line = child.wait_line("error", 5)
            if child.proc.returncode == 0 or line is None or child.bad:
                fail(f"--child {args}: exit {child.proc.returncode}, line {line}, bad {child.bad[:3]}", child)
            child.end()
            return line.get("error"), child.lines

        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as taken:
            taken.bind(("127.0.0.1", 0))
            taken.listen(1)
            env = node_env(os.path.join(root, "data-port"))
            env["PP_NODE_STATUS_ADDR"] = f"127.0.0.1:{taken.getsockname()[1]}"
            kind, out = refused_kind([], env)
            if kind != "status_port":
                fail(f"status port taken: output {out}")
            print("status port taken: refused (status_port)")
        bad_config = os.path.join(root, "not-json.json")
        with open(bad_config, "w", encoding="utf-8") as f:
            f.write("{ this is not json")
        kind, out = refused_kind(["--config", bad_config], node_env(os.path.join(root, "data-config")))
        if kind != "config":
            fail(f"config not JSON: output {out}")
        print("config not JSON: refused (config)")
        env = node_env(os.path.join(root, "data-strangers-env"))
        env["PP_NODE_MEDIA_RELAY_STRANGERS"] = "sometimes"
        kind, out = refused_kind([], env)
        if kind != "config":
            fail(f"a setting's value not taken, from the environment: output {out}")
        print("a setting's value not taken, from the environment: refused (config)")
        bad_value = os.path.join(root, "strangers-sometimes.json")
        with open(bad_value, "w", encoding="utf-8") as f:
            json.dump({"mesh": {"media_relay_strangers": "sometimes"}}, f)
        kind, out = refused_kind(["--config", bad_value], node_env(os.path.join(root, "data-strangers-file")))
        if kind != "config":
            fail(f"a setting's value not taken, from the file: output {out}")
        print("a setting's value not taken, from the file: refused (config)")
        # Even lengths, so the first is refused for a character that is not hex, not for its length.
        for seed, what, says in (("zz" * 32, "not hex", "hex character"),
                                 ("00" * 16, "16 bytes, short of 32", "PP_NODE_IDENTITY_SEED")):
            env = node_env(os.path.join(root, "data-seed-" + str(len(seed))))
            env["PP_NODE_IDENTITY_SEED"] = seed
            kind, out = refused_kind([], env)
            message = next((line.get("message", "") for line in out if line.get("error")), "")
            if kind != "config" or says not in message:
                fail(f"an identity seed {what}: output {out}")
            print(f"an identity seed {what}: refused (config)")

        # 9. Its standard error full and never read: the stop after the input's end hangs, and the bound ends it. What
        # the node keeps reads whole at the next start on the same data (its files and stores survive the kill).
        held_dir = os.path.join(root, "data-held")
        first_held = Child(binary, held_dir)
        try:
            if first_held.wait_line("claim_code", START_S) is None:
                fail("no claim code line before the held stop", first_held)
        finally:
            first_held.proc.stdin.close()
            first_held.proc.wait(timeout=STOP_S)
        read_end, write_end = os.pipe()
        flags = fcntl.fcntl(write_end, fcntl.F_GETFL)
        fcntl.fcntl(write_end, fcntl.F_SETFL, flags | os.O_NONBLOCK)
        try:
            while True:
                os.write(write_end, b"x" * 4096)
        except BlockingIOError:
            pass
        fcntl.fcntl(write_end, fcntl.F_SETFL, flags)
        env = node_env(held_dir)
        env["PP_NODE_IDENTITY_SEED"] = first_held.env["PP_NODE_IDENTITY_SEED"]
        held = subprocess.Popen([binary, "--child"], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL,
                                stderr=write_end, env=env)
        os.close(write_end)
        try:
            time.sleep(3)
            if held.poll() is not None:
                fail(f"the held child ended before its input did (exit {held.returncode})")
            began = time.monotonic()
            held.stdin.close()
            try:
                code = held.wait(timeout=60)
            except subprocess.TimeoutExpired:
                fail("a held stop was not ended by the bound within 60 s")
            took = time.monotonic() - began
            if code != 3 or took < 15:
                fail(f"held stop: exit {code} after {took:.1f} s (want 3, at the bound)")
        finally:
            if held.poll() is None:
                held.kill()
            os.close(read_end)
        print(f"a held stop: ended at the bound (exit 3, {took:.0f} s)")
        again = Child(binary, held_dir, env=env)
        try:
            if again.wait_line("claim_code", START_S) is None:
                fail(f"the next start on the same data did not run (exit {again.proc.poll()})", again)
            again.proc.stdin.close()
            code = again.proc.wait(timeout=STOP_S)
            if code != 0:
                fail(f"the next start's stop: exit {code}", again)
        finally:
            again.end()
        print("the next start on the same data: ran, and stopped cleanly")

        # 5. SIGTERM while its parent's pipe is still open: the read that waits on the pipe does not hold the exit.
        termed = Child(binary, os.path.join(root, "data-term"))
        try:
            if termed.wait_line("claim_code", START_S) is None:
                fail("no claim code line before SIGTERM", termed)
            termed.proc.send_signal(signal.SIGTERM)
            try:
                code = termed.proc.wait(timeout=STOP_S)
            except subprocess.TimeoutExpired:
                fail(f"no stop within {STOP_S} s of SIGTERM with its input still open", termed)
            if code != 0:
                fail(f"exit {code} after SIGTERM", termed)
            print("SIGTERM with its input open: stopped cleanly")
        finally:
            termed.end()
    print("OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
