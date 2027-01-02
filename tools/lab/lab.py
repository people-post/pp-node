#!/usr/bin/env python3
"""The node lab (tools/lab/README.md; projects/node-lab): what a pp-node does for others, on real sockets, NATs and time,
and between this build and released ones. Runs inside the labs' privileged container on pp-cpp-amp's lab machinery
(netlab.py, labnode.py — run.sh mounts them); exits non-zero when a scenario fails.

Each scenario builds a network shape, starts the real pp-node or pp-node-plus as an operator starts it (its
environment, its data folder, `pp-node-plus operator` for the relay's certificate) and devices (pp-node-lab-client,
one per device), and judges the node from outside (NL009): what the devices get from it, and what it reports
(/status, /metrics, its log, its data folder). A scenario in VERSIONS runs again with some processes from a released
version (--old-node, --old-client), each way round (NL004), or with a device whose mesh is older than the node's
(--old-seat: this commit's client at an older pp-cpp-mesh pin)."""

import argparse
import glob
import hashlib
import json
import os
import shutil
import signal
import subprocess
import sys
import time
import traceback

from labnode import LabNode
from netlab import PORT, Scenario, sh

STATUS_PORT = 18518
# The relay role's receipts last 7 days at most (pp-specs PROVIDER_RECEIPT.md).
RECEIPT_MAX_MS = 7 * 24 * 60 * 60 * 1000


def seed_hex(name, salt):
    """A fixed 32-byte seed per name, so a run's PeerIds and accounts read the same every night."""
    return hashlib.sha256(f"pp-node-lab:{salt}:{name}".encode()).hexdigest()


# --- The node -------------------------------------------------------------------------------------------------------


class PpNode:
    """The real binary in a namespace, as an operator runs it (NL002), read from outside (NL009)."""

    def __init__(self, scenario, name, ns, ip, binary, env, released=False):
        self.s, self.name, self.ns, self.ip, self.binary = scenario, name, ns, ip, binary
        self.released = released
        self.data_dir = os.path.join(scenario.out, f"{scenario.name}-{name}")
        shutil.rmtree(self.data_dir, ignore_errors=True)
        self.log_path = os.path.join(scenario.out, f"{scenario.name}-{name}.log")
        open(self.log_path, "w").close()
        self.env = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
            "HOME": self.data_dir,
            # The profile's PIN under the name its release reads: PP_PIN since 10.2, PP_BROWSER_PIN before.
            ("PP_BROWSER_PIN" if released else "PP_PIN"): "lab-pin",
            "PP_NODE_DATA_DIR": self.data_dir,
            "PP_NODE_AMP_UDP_PORT": str(PORT),
            "PP_NODE_STATUS_ADDR": f"127.0.0.1:{STATUS_PORT}",
            "PP_NODE_IDENTITY_SEED": seed_hex(name, "node"),
            "PP_NODE_ADVERTISE_MULTIADDRS": f"/ip4/{ip}/udp/{PORT}/adp/2",
            # The container has no internet: nothing to register with or publish to.
            "PP_NODE_MESH_PUBLISH": "0",
            **env,
        }
        self.proc = None
        self.peer_id = None
        self.starts = 0

    def operator(self, *args):
        """`<binary> operator …` on this node's folder, the node stopped (it takes the data folder's lock)."""
        with open(self.log_path, "a") as log:
            log.write(f"--- operator {' '.join(args)}\n")
            log.flush()
            return subprocess.run(["ip", "netns", "exec", self.ns, self.binary, "operator", *args], env=self.env,
                                  stdout=log, stderr=subprocess.STDOUT, timeout=60).returncode

    def start(self, timeout=30):
        """Started, and ready: /healthz answers. Its PeerId from /status."""
        log = open(self.log_path, "a")
        self.starts += 1
        log.write(f"--- start {self.starts}\n")
        log.flush()
        self.proc = subprocess.Popen(["ip", "netns", "exec", self.ns, self.binary], env=self.env, stdin=subprocess.DEVNULL,
                                     stdout=log, stderr=subprocess.STDOUT)
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if self.proc.poll() is not None:
                raise RuntimeError(f"{self.name} exited at start ({self.proc.returncode}): see {self.log_path}")
            try:
                if json.loads(self.http("/healthz")).get("ok"):
                    break
            except (subprocess.SubprocessError, ValueError):
                pass
            time.sleep(0.2)
        else:
            raise RuntimeError(f"{self.name}: /healthz did not answer within {timeout} s")
        status = self.status()
        listen = status.get("listen_addrs") or [status.get("listen", "")]
        self.peer_id = listen[0].rsplit("/p2p/", 1)[-1] if listen and "/p2p/" in listen[0] else None
        if not self.peer_id:
            raise RuntimeError(f"{self.name}: no PeerId in /status")
        return status

    def stop(self, timeout=15):
        """SIGTERM: the exit code and how long the orderly stop took (None: killed past `timeout`)."""
        if not self.proc or self.proc.poll() is not None:
            return self.proc.returncode if self.proc else None, 0.0
        began = time.monotonic()
        self.proc.send_signal(signal.SIGTERM)
        try:
            code = self.proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
            return None, round(time.monotonic() - began, 1)
        return code, round(time.monotonic() - began, 1)

    def restart(self):
        code, seconds = self.stop()
        self.start()
        return code, seconds

    def http(self, path):
        """GET on its status HTTP, inside its namespace (it listens on 127.0.0.1 there)."""
        return subprocess.run(
            ["ip", "netns", "exec", self.ns, "python3", "-c",
             "import sys, urllib.request; sys.stdout.write(urllib.request.urlopen(sys.argv[1], timeout=5).read()"
             ".decode())", f"http://127.0.0.1:{STATUS_PORT}{path}"],
            capture_output=True, text=True, timeout=10, check=True).stdout

    def status(self):
        return json.loads(self.http("/status"))

    def metrics(self):
        """/metrics as {(name, ((label, value), …)): value}."""
        out = {}
        for line in self.http("/metrics").splitlines():
            if not line or line.startswith("#"):
                continue
            series, _, value = line.rpartition(" ")
            name, labels = series, ()
            if "{" in series:
                name, rest = series.split("{", 1)
                pairs = []
                for part in rest.rstrip("}").split('",'):
                    if "=" in part:
                        key, val = part.split("=", 1)
                        pairs.append((key.strip(), val.strip().strip('"')))
                labels = tuple(sorted(pairs))
            try:
                out[(name, labels)] = float(value)
            except ValueError:
                pass
        return out

    def relay_dir(self):
        found = glob.glob(os.path.join(self.data_dir, "profiles", "*", "relay"))
        return found[0] if found else None

    def multiaddr(self):
        return f"/ip4/{self.ip}/udp/{PORT}/adp/2/p2p/{self.peer_id}"


def released_major(node):
    """A released node's major version, from pp_build_info (in /metrics since 11.0.0); None before 11.0.0 (or this
    build's node)."""
    if not node.released:
        return None
    for (name, labels), _ in node.metrics().items():
        if name == "pp_build_info":
            version = dict(labels).get("version", "")
            if version.split(".")[0].isdigit():
                return int(version.split(".")[0])
    return None


def metric(metrics, name, **labels):
    """The sum of `name`'s series whose labels include `labels`."""
    want = set(labels.items())
    return sum(v for (n, l), v in metrics.items() if n == name and want <= set(l))


# --- The device -----------------------------------------------------------------------------------------------------


class LabClient(LabNode):
    """pp-node-lab-client's commands (src/app/tools/lab-client)."""

    def __init__(self, *args, **kwargs):
        super().__init__(*args, **kwargs)
        self.account = self.ready.get("account", "")

    def do(self, cmd, timeout=30, **fields):
        return self.command(cmd, timeout, cmd=cmd, **fields)

    def quit(self, timeout=20):
        if self.proc.poll() is not None:
            return self.proc.returncode
        return super().quit(timeout)


class NodeScenario(Scenario):
    """Amp's Scenario with the node lab's two kinds of process: `server` (pp-node / pp-node-plus) and `client`
    (pp-node-lab-client), each from this build or, where `versions` says "old", a released one; a client where it says
    "old-seat", this commit's built at an older pp-cpp-mesh pin."""

    def __init__(self, name, bin_dir, out, old_node=None, old_client=None, versions=None, old_seat=None):
        super().__init__(name, os.path.join(bin_dir, "pp-node-lab-client"), out, LabClient)
        self.bin_dir, self.old_node, self.old_client, self.old_seat = bin_dir, old_node, old_client, old_seat
        self.versions = versions or {}
        self.servers = []

    def server(self, name, ns, ip, edition="pp-node", env=None):
        released = self.versions.get(name) == "old"
        binary = os.path.join(self.old_node if released else self.bin_dir, edition)
        node = PpNode(self, name, ns, ip, binary, env or {}, released)
        self.servers.append(node)
        return node

    def client(self, name, ns, *args):
        binary = {"old": self.old_client, "old-seat": self.old_seat}.get(self.versions.get(name), self.binary)
        node = LabClient(binary, name, ["--port", str(PORT), "--account-seed", seed_hex(name, "account"), *args],
                         prefix=["ip", "netns", "exec", ns],
                         log_path=os.path.join(self.out, f"{self.name}-{name}.log"))
        self.nodes.append(node)
        return node

    def close(self):
        for server in self.servers:
            code, seconds = server.stop()
            self.results[f"{server.name}: last stop"] = {"exit": code, "seconds": seconds}
        super().close()


# --- Shapes -----------------------------------------------------------------------------------------------------------


def public_node(s, name="node", ip="11.0.0.10"):
    """The routed internet (two edges, two core routers between) and a namespace for a node on `mid`."""
    s.net.routed_internet()
    s.net.host(name, "mid", f"{ip}/24")
    s.net.service_routes(name)
    return ip


def behind_nat(s, name, index, edge, nat):
    """`name` on a LAN of its own behind a `nat` ("cone" or "symmetric") router on edge "a" or "b". Its LAN address
    and its router's public one."""
    n = s.net
    prefix = "11.0.1" if edge == "a" else "11.0.2"
    lan = f"lan{index}"
    router = f"r{index}"
    wan_ip = f"{prefix}.{10 + index}"
    n.bridge(lan)
    n.router(router, f"edge{edge}", f"{wan_ip}/24", lan, f"192.168.{index}.1/24", nat, wan_gateway=f"{prefix}.1")
    lan_ip = f"192.168.{index}.2"
    n.host(name, lan, f"{lan_ip}/24", f"192.168.{index}.1")
    return lan_ip, wan_ip


def addr(peer_id, ip):
    return f"/ip4/{ip}/udp/{PORT}/adp/2/p2p/{peer_id}"


def until(check, timeout, step=0.25):
    """Polls `check()` until it is truthy or `timeout`; its last value."""
    end = time.monotonic() + timeout
    while True:
        value = check()
        if value or time.monotonic() > end:
            return value
        time.sleep(step)


# --- Scenarios --------------------------------------------------------------------------------------------------------


def circuit_relay(s):
    """N1 — circuit relay through symmetric NATs. A public pp-node (circuit relay on); devices A and B each behind its
    own symmetric NAT, on the two edges. B parks on the node. A dialling B directly (B's router's address, B's LAN
    address) fails within 10 s. A bridges to B by PeerId only through the node within 5 s; 50 echoes of 1 KiB come
    back, none lost; B shows the bridge inbound from A. A bridge to a PeerId the node does not know is refused, not
    timed out. After both close, the node holds no bridge (/metrics), and a new bridge opens."""
    ip = public_node(s)
    node = s.server("node", "node", ip, "pp-node", {"PP_NODE_CAP_CIRCUIT_RELAY": "1"})
    node.start()
    s.results["node"] = node.peer_id
    a_lan, a_wan = behind_nat(s, "a", 1, "a", "symmetric")
    b_lan, b_wan = behind_nat(s, "b", 2, "b", "symmetric")
    seed = node.multiaddr()
    a = s.client("a", "a", "--seed", seed)
    b = s.client("b", "b", "--seed", seed)

    # Both park, as an app's devices park on their seed. A's park also keeps its link to the node warm; N1-cold runs
    # without it (before pp-cpp-mesh v13.4 a cold link went at Amp's 5 s liveness window, before the node's refusal of
    # an unknown PeerId came after its 6 s far-leg wait: README § What it found).
    parked = b.do("park", node=node.peer_id)
    s.expect("B parks on the node", parked.get("ok"), parked)
    s.expect("A parks on the node", a.do("park", node=node.peer_id).get("ok"), "")
    before = node.metrics()

    for ip_b in (b_wan, b_lan):
        a.do("endpoint", peer=b.peer_id, multiaddr=addr(b.peer_id, ip_b))
    dial = a.do("dial", peer=b.peer_id, timeout_ms=10000)
    s.expect("A's direct dial to B fails within 10 s", not dial.get("ok") and dial.get("ms", 1e9) <= 10500, dial)

    bridge = a.do("bridge", node=node.peer_id, to=b.peer_id, timeout_ms=5000)
    during = node.metrics()
    s.expect("A bridges to B by PeerId through the node within 5 s",
             bridge.get("ok") and bridge.get("ms", 1e9) <= 5000, bridge)
    if not bridge.get("ok"):
        return
    echo = a.do("bridge_echo", tunnel=bridge["tunnel"], count=50, size=1024, timeout_ms=20000)
    s.expect("50 echoes of 1 KiB come back, none lost",
             echo.get("sent") == 50 and echo.get("received") == 50, echo)
    inbound = [x for x in b.do("bridges").get("open", []) if x.get("inbound")]
    s.expect("B shows the bridge inbound from A", any(x.get("peer") == a.peer_id for x in inbound), inbound)

    # A PeerId nobody parked: a device that was never on the node.
    ghost = s.client("ghost", "a", "--port", str(PORT + 1))
    ghost_id = ghost.peer_id
    ghost.quit()
    refused = a.do("bridge", node=node.peer_id, to=ghost_id, timeout_ms=15000)
    s.expect("a bridge to a PeerId the node does not know is refused, not timed out",
             not refused.get("ok") and refused.get("code") == "target_not_reserved" and refused.get("ms", 1e9) < 15000,
             refused)

    a.do("bridge_close", tunnel=bridge["tunnel"])
    for x in inbound:
        b.do("bridge_close", tunnel=x["tunnel"])
    tunnels = lambda m: (metric(m, "pp_circuit_relay_tunnels", state="bridged"),  # noqa: E731
                         metric(m, "pp_circuit_relay_tunnels", state="setup"))
    until(lambda: tunnels(node.metrics()) == (0, 0), 10)
    after = node.metrics()
    s.results["metrics"] = {
        "tunnels_during": tunnels(during),
        "tunnels_after": tunnels(after),
        "reservations": metric(after, "pp_circuit_relay_reservations"),
        "bridged_total": metric(after, "pp_circuit_relay_tunnels_total", result="bridged"),
        "bridge_failures": {dict(l).get("reason"): v for (n, l), v in after.items()
                            if n == "pp_circuit_relay_bridge_failures_total" and v},
    }
    s.expect("the node held the bridge", tunnels(during)[0] == 1, s.results["metrics"])
    s.expect("after both close, the node holds no bridge, and the two reservations still",
             tunnels(after) == (0, 0) and metric(after, "pp_circuit_relay_reservations") == 2, s.results["metrics"])
    s.expect("the node counted the bridge", s.results["metrics"]["bridged_total"] >= 1,
             s.results["metrics"])
    s.expect("A and B hold no bridge", not a.do("bridges").get("open") and not b.do("bridges").get("open"), "")

    again = a.do("bridge", node=node.peer_id, to=b.peer_id, timeout_ms=5000)
    s.expect("a new bridge opens", again.get("ok"), again)
    if again.get("ok"):
        echo = a.do("bridge_echo", tunnel=again["tunnel"], count=10, size=1024, timeout_ms=10000)
        s.expect("and carries bytes", echo.get("received") == 10, echo)
        a.do("bridge_close", tunnel=again["tunnel"])


def link_to(client, peer):
    """`client`'s links to `peer` as its snapshot gives them: [{"kind", "last_rx_age_ms"}] (none: no link)."""
    return [{"kind": x.get("kind"), "last_rx_age_ms": x.get("last_rx_age_ms")}
            for x in client.do("snapshot").get("links", []) if x.get("peer") == peer]


def circuit_relay_cold(s):
    """N1-cold — N1 without A's park: nothing keeps A's link to the node warm but its circuit requests (pp-cpp-mesh
    v13.4 holds it warm while a request waits, at each end on its own). B parks on the node; A associates with it,
    then stays idle past Amp's 5 s liveness window. A bridges to B by PeerId only within 5 s; 50 echoes of 1 KiB come
    back. Idle again past the window, A bridges to a PeerId the node does not know: the coded refusal
    target_not_reserved arrives (after the node's 6 s far-leg wait), not a closed channel. After A closes, the node
    holds no bridge and B's reservation still."""
    idle_s = 7  # past Amp's 5 s liveness window for a cold link
    ip = public_node(s)
    node = s.server("node", "node", ip, "pp-node", {"PP_NODE_CAP_CIRCUIT_RELAY": "1"})
    node.start()
    s.results["node"] = node.peer_id
    behind_nat(s, "a", 1, "a", "symmetric")
    behind_nat(s, "b", 2, "b", "symmetric")
    seed = node.multiaddr()
    a = s.client("a", "a", "--seed", seed)
    b = s.client("b", "b", "--seed", seed)

    parked = b.do("park", node=node.peer_id)
    s.expect("B parks on the node", parked.get("ok"), parked)
    # A does not park: a direct association and nothing after it.
    dial = a.do("dial", peer=node.peer_id, timeout_ms=10000)
    s.expect("A associates with the node", dial.get("ok"), dial)

    time.sleep(idle_s)
    s.results["a_link_before_bridge"] = link_to(a, node.peer_id)
    bridge = a.do("bridge", node=node.peer_id, to=b.peer_id, timeout_ms=5000)
    s.results["bridge"] = bridge
    s.expect(f"A, idle {idle_s} s, bridges to B by PeerId through the node within 5 s",
             bridge.get("ok") and bridge.get("ms", 1e9) <= 5000, bridge)
    if bridge.get("ok"):
        echo = a.do("bridge_echo", tunnel=bridge["tunnel"], count=50, size=1024, timeout_ms=20000)
        s.expect("50 echoes of 1 KiB come back, none lost",
                 echo.get("sent") == 50 and echo.get("received") == 50, echo)
        a.do("bridge_close", tunnel=bridge["tunnel"])
        for x in b.do("bridges").get("open", []):
            b.do("bridge_close", tunnel=x["tunnel"])

    ghost = s.client("ghost", "a", "--port", str(PORT + 1))
    ghost_id = ghost.peer_id
    ghost.quit()
    time.sleep(idle_s)
    s.results["a_link_before_refusal"] = link_to(a, node.peer_id)
    refused = a.do("bridge", node=node.peer_id, to=ghost_id, timeout_ms=15000)
    s.results["refusal"] = refused
    s.results["a_link_after_refusal"] = link_to(a, node.peer_id)
    s.expect(f"A, idle {idle_s} s, bridging to a PeerId the node does not know: target_not_reserved, not closed",
             not refused.get("ok") and refused.get("code") == "target_not_reserved" and refused.get("ms", 1e9) < 15000,
             refused)

    tunnels = lambda m: (metric(m, "pp_circuit_relay_tunnels", state="bridged"),  # noqa: E731
                         metric(m, "pp_circuit_relay_tunnels", state="setup"))
    until(lambda: tunnels(node.metrics()) == (0, 0), 10)
    after = node.metrics()
    s.results["metrics"] = {
        "tunnels_after": tunnels(after),
        "reservations": metric(after, "pp_circuit_relay_reservations"),
        "bridged_total": metric(after, "pp_circuit_relay_tunnels_total", result="bridged"),
        "bridge_failures": {dict(l).get("reason"): v for (n, l), v in after.items()
                            if n == "pp_circuit_relay_bridge_failures_total" and v},
    }
    s.expect("after A closes, the node holds no bridge, and B's reservation still",
             tunnels(after) == (0, 0) and metric(after, "pp_circuit_relay_reservations") == 1, s.results["metrics"])


def relay_role(s):
    """N2 — the relay role over Amp: register → receipt → mailbox. A public pp-node-plus (relay role on),
    self-certified with owner O; O's device behind a cone NAT, I's (an invitee) behind a symmetric one, S (a stranger)
    behind another cone NAT. Each device's relay_identity names the relay, its owner O, serves Amp and certifies the
    PeerId dialled. O registers with a card listing the relay: 200 and a receipt of at most 7 days, not past the
    registration. I without an invite: invite_required; with O's invite: 200 and a receipt. I renews: a later
    receipt. I watches; O sends to I with I's grant: 200, I's watch says mail within 2 s, I polls the record (sender O,
    its size) and acks. The node restarted with its signing key moved aside: I's renew answers registrar_unavailable
    (503), I's poll still answers; key back, restarted: renew 200; registrations and mail kept over both restarts. O
    revokes I's invite: answered with a receipt revoke; I's renew: receipt_revoked; I still collects what was there
    (collect-only), and a new send to I is refused. pp_relay_calls_total moved for each op with its outcome."""
    ip = public_node(s)
    node = s.server("node", "node", ip, "pp-node-plus", {"PP_NODE_RELAY_ENABLED": "1"})
    behind_nat(s, "o", 1, "a", "cone")
    behind_nat(s, "i", 2, "b", "symmetric")
    behind_nat(s, "s", 3, "a", "cone")
    o = s.client("o", "o")
    i = s.client("i", "i")
    stranger = s.client("s", "s")

    # The relay's certificate, as a person running their own relay makes it (node-relay NR012).
    operator_key = os.path.join(s.out, f"{s.name}-operator.key")
    if os.path.exists(operator_key):
        os.remove(operator_key)
    code = node.operator("self-certify", "--operator-key", operator_key, "--owner", o.account)
    s.expect("the operator self-certifies the relay, owner O", code == 0, code)
    node.start()
    relay = node.peer_id
    for device in (o, i, stranger):
        device.do("endpoint", peer=relay, multiaddr=node.multiaddr())

    identities = {d.name: d.do("relay_identity", node=relay) for d in (o, i, stranger)}
    relay_id = identities["o"].get("relay_id")
    for name, ident in identities.items():
        s.expect(f"{name}: relay_identity names the relay and its owner O, serves Amp, certifies the PeerId",
                 ident.get("ok") and ident.get("relay_id") == relay_id and ident.get("owner") == o.account
                 and ident.get("amp") and ident.get("certifies_peer"), ident)
    if not relay_id:
        return

    o.do("card", owned_relays=[relay_id])
    own = o.do("relay_register", node=relay)
    receipt = own.get("receipt") or {}
    s.expect("O registers with its card: 200 and a receipt of at most 7 days, not past the registration",
             own.get("ok") and receipt.get("account_id") == o.account
             and 0 < receipt.get("expires_at", 0) - receipt.get("issued_at", 0) <= RECEIPT_MAX_MS
             and receipt.get("expires_at", 0) <= own.get("until", 0), own)

    no_invite = i.do("relay_register", node=relay)
    s.expect("I without an invite: invite_required", no_invite.get("code") == "invite_required", no_invite)
    s.expect("S, a stranger: invite_required",
             stranger.do("relay_register", node=relay).get("code") == "invite_required", "")
    invite = o.do("invite", **{"for": i.account})
    joined = i.do("relay_register", node=relay, invite=invite.get("invite"))
    first = joined.get("receipt") or {}
    s.expect("I with O's invite: 200 and a receipt", joined.get("ok") and first.get("account_id") == i.account, joined)

    time.sleep(1.1)
    renewed = i.do("receipt_renew", node=relay)
    later = renewed.get("receipt") or {}
    s.expect("I renews: a later receipt", renewed.get("ok") and later.get("issued_at", 0) > first.get("issued_at", 0)
             and later.get("receipt_id") != first.get("receipt_id"), renewed)

    watching = i.do("watch", node=relay)
    s.expect("I watches its mailbox", watching.get("ok"), watching)
    grant = i.do("grant", to=o.account)
    sent = o.do("send", node=relay, to=i.account, size=300, grant=grant.get("grant"))
    s.expect("O sends to I with I's grant: 200", sent.get("ok"), sent)
    try:
        i.wait("mail", 2)
        told = True
    except Exception:  # noqa: BLE001 - the wait's timeout is the finding
        told = False
    s.expect("I's watch says mail within 2 s", told, "")
    polled = i.do("poll", node=relay)
    records = polled.get("records", [])
    s.expect("I polls the record: sender O, its size",
             polled.get("ok") and len(records) == 1 and records[0].get("sender") == o.account
             and records[0].get("size") == 300, polled)
    acked = i.do("ack", node=relay, cursor=polled.get("cursor", ""))
    s.expect("I acks", acked.get("ok"), acked)

    m = node.metrics()
    calls = {(dict(l).get("op"), dict(l).get("outcome")): v for (n, l), v in m.items() if n == "pp_relay_calls_total"}
    s.results["calls_before_restart"] = {f"{op}/{outcome}": v for (op, outcome), v in calls.items() if v}
    for op, outcome in [("relay_identity", "ok"), ("register_start", "ok"), ("register", "ok"),
                        ("register", "refused"), ("receipt", "ok"), ("send", "ok"), ("poll_inbox", "ok"),
                        ("ack_inbox", "ok")]:
        s.expect(f"pp_relay_calls_total{{op={op},outcome={outcome}}} moved", calls.get((op, outcome), 0) >= 1,
                 s.results["calls_before_restart"])
    s.expect("pp_relay_registrations 2", metric(m, "pp_relay_registrations") == 2, metric(m, "pp_relay_registrations"))

    # The relay's signing key moved aside: it cannot sign its owner's receipts.
    seed_file = os.path.join(node.relay_dir() or "", "signing.seed")
    code, seconds = node.stop()
    s.results["first stop"] = {"exit": code, "seconds": seconds}
    s.expect("the node stops in order on SIGTERM", code == 0 and seconds <= 10, s.results["first stop"])
    os.rename(seed_file, seed_file + ".aside")
    node.start()
    unavailable = i.do("receipt_renew", node=relay)
    s.expect("without its signing key: I's renew answers registrar_unavailable (503)",
             unavailable.get("code") == "registrar_unavailable" and unavailable.get("status") == 503, unavailable)
    kept = i.do("poll", node=relay)
    s.expect("I's poll still answers, the mail kept over the restart",
             kept.get("ok") and len(kept.get("records", [])) == 1, kept)

    node.stop()
    os.rename(seed_file + ".aside", seed_file)
    node.start()
    back = i.do("receipt_renew", node=relay)
    s.expect("key back, restarted: I's renew 200", back.get("ok"), back)
    m = node.metrics()
    s.expect("registrations kept over both restarts", metric(m, "pp_relay_registrations") == 2,
             metric(m, "pp_relay_registrations"))

    revoked = o.do("invite_revoke", node=relay, account=i.account, delete_mail=False)
    record = revoked.get("receipt_revoke") or {}
    s.expect("O revokes I's invite: answered with a receipt revoke",
             revoked.get("ok") and record.get("account_id") == i.account, revoked)
    gone = i.do("receipt_renew", node=relay)
    s.expect("I's renew: receipt_revoked", gone.get("code") == "receipt_revoked", gone)
    collect = i.do("poll", node=relay)
    s.expect("I still collects what was there (collect-only)",
             collect.get("ok") and len(collect.get("records", [])) == 1, collect)
    refused = o.do("send", node=relay, to=i.account, size=10, grant=grant.get("grant"))
    s.expect("a new send to I is refused", not refused.get("ok") and refused.get("code") == "recipient_not_registered",
             refused)

    m = node.metrics()
    calls = {(dict(l).get("op"), dict(l).get("outcome")): v for (n, l), v in m.items() if n == "pp_relay_calls_total"}
    s.results["calls_after_restarts"] = {f"{op}/{outcome}": v for (op, outcome), v in calls.items() if v}
    for op, outcome in [("receipt", "ok"), ("receipt", "refused"), ("invite-revoke", "ok"), ("poll_inbox", "ok"),
                        ("send", "refused")]:
        s.expect(f"pp_relay_calls_total{{op={op},outcome={outcome}}} moved after the restarts",
                 calls.get((op, outcome), 0) >= 1, s.results["calls_after_restarts"])
    # A revoked invitee keeps its registration, collect-only: it is still counted.
    s.results["registrations_after_revoke"] = metric(m, "pp_relay_registrations")


# N3's numbers (DESIGN § The scenarios): a frame every 20 ms; no gap past 250 ms on a clean path; at least 90 % of a
# publisher's frames through a lossy link; a short cut and a long one, both well inside Amp's unanswered-send window
# (below); a reattach heard within 5 s.
MEDIA_INTERVAL_MS = 20
MEDIA_MAX_GAP_MS = 250
MEDIA_LOSSY_SHARE = 0.9
MEDIA_LOSSY_S = 20
MEDIA_CUT_S = 4
# A link that sends and hears nothing back for its unanswered-send window is probed and, unanswered 2 s later, dropped
# at whichever end sends (pp-cpp-amp v9.7.0, pp-cpp-mesh v13.8.0: 15 s for every role, the same at both ends). An 8 s
# gap of a device's own network is ridden through at both ends (`long_cut_8s`): the seat is kept, as before v9.6.0,
# whose 5 s window (about 7 s with the grace) lost it.
MEDIA_LONG_CUT_S = 8
MEDIA_REATTACH_MS = 5000
# A seat whose device vanished is let go once the node's link to it is judged dead. The node is the sender (it forwards
# the others' frames to the seat), so its own Amp decides: its unanswered-send window (15 s) and the probe's 2 s grace,
# then the next sweep, about 17 s, and a margin. A released node before pp-cpp-amp v9.6.0 (the version runs' older node)
# waits out the hot link's window instead: Amp's hot keepalive every 20 s, dead after 2.5 of them (pp-cpp-amp
# docs/KEEPALIVE.md), 44-50 s measured, and a margin. The times are kept in summary.json.
VANISHED_SEAT_S = 20
VANISHED_SEAT_OLD_NODE_S = 55


def vanished_seat_s(s):
    """The bound on letting a vanished seat go: the node's Amp decides (this build's, or a released node's)."""
    return VANISHED_SEAT_OLD_NODE_S if s.versions.get("node") == "old" else VANISHED_SEAT_S


# The lossy profile (the compose labs' `lossy`, DESIGN § The network shapes), on a device's access link both ways.
LOSSY = "delay 75ms 15ms loss 3%"
# A cut: the device's router forwards no UDP datagram either way (a drop in the device's own namespace would fail its
# sends there and then, which no cut on the way does).
UDP_CUT = "table inet cut {\n  chain held {\n    type filter hook forward priority 0;\n    meta l4proto udp drop\n  }\n}\n"


def impair(s, device, router, spec):
    """`spec` (netem) on `device`'s access link, both ways: its own egress and its router's towards it."""
    s.net.netem(device, "eth0", spec)
    s.net.netem(router, "lan", spec)


def clear_impairment(device, router):
    for ns, dev in ((device, "eth0"), (router, "lan")):
        subprocess.run(["ip", "netns", "exec", ns, "tc", "qdisc", "del", "dev", dev, "root"], check=False,
                       stderr=subprocess.DEVNULL)


def media_window(seats, seconds):
    """Each seat's media_stats over the next `seconds` (counted from now: the counts are reset first)."""
    for seat in seats:
        seat.do("media_stats")
    time.sleep(seconds)
    return {seat.name: seat.do("media_stats") for seat in seats}


def heard(stats, stream):
    return (stats.get("rx") or {}).get(str(stream)) or {}


def hears_again(seat, streams, timeout):
    """`seat`'s media_stats polled until a frame of each of `streams` came (or `timeout`): what it heard, and whether
    the seat held."""
    frames = {str(stream): 0 for stream in streams}
    stats = {}
    end = time.monotonic() + timeout
    while True:
        stats = seat.do("media_stats")
        for stream in streams:
            frames[str(stream)] += heard(stats, stream).get("frames", 0)
        if all(frames.values()) or time.monotonic() > end:
            return {"frames": frames, "attached": stats.get("attached"), "ended": stats.get("ended")}
        time.sleep(0.25)


def long_cut(node, seat, router, streams, others, stream):
    """`seat`'s router (`router`) forwards no UDP for MEDIA_LONG_CUT_S: when (if at all) the seat ends at its own
    end and the node's seat count drops, whether it hears `streams` again after the cut, and whether `others` hear its
    `stream` again."""
    record = {"cut_s": MEDIA_LONG_CUT_S, "seat_lost_s": None, "ended": "", "node_seats_before": None,
              "node_dropped_seat_s": None}
    record["node_seats_before"] = metric(node.metrics(), "pp_media_relay_participants")
    seat.do("media_stats")
    subprocess.run(["ip", "netns", "exec", router, "nft", "-f", "-"], input=UDP_CUT, text=True, check=True)
    began = time.monotonic()
    try:
        while time.monotonic() - began < MEDIA_LONG_CUT_S:
            now = round(time.monotonic() - began, 1)
            if record["seat_lost_s"] is None:
                stats = seat.do("media_stats")
                if not stats.get("attached") or stats.get("ended"):
                    record["seat_lost_s"] = now
                    record["ended"] = stats.get("ended", "")
            if record["node_dropped_seat_s"] is None and \
                    metric(node.metrics(), "pp_media_relay_participants") < record["node_seats_before"]:
                record["node_dropped_seat_s"] = now
            time.sleep(0.25)
    finally:
        subprocess.run(["ip", "netns", "exec", router, "nft", "delete", "table", "inet", "cut"], check=True)
    for other in others:
        other.do("media_stats")
    after = hears_again(seat, streams, MEDIA_REATTACH_MS / 1000)
    record["after"] = after
    if record["seat_lost_s"] is None and (not after["attached"] or after["ended"]):
        record["seat_lost_s"] = f"after the cut ({after['ended']})"
        record["ended"] = after["ended"]
    if record["node_dropped_seat_s"] is None and \
            metric(node.metrics(), "pp_media_relay_participants") < record["node_seats_before"]:
        record["node_dropped_seat_s"] = "after the cut"
    record["seat_kept"] = record["seat_lost_s"] is None and record["node_dropped_seat_s"] is None
    time.sleep(1)
    record["others_heard"] = {other.name: heard(other.do("media_stats"), stream).get("frames", 0) for other in others}
    return record


def media_relay(s):
    """N3 — the media relay's seats. A public pp-node (media relay on); A and B behind symmetric NATs, C behind a cone
    NAT, a viewer V behind another cone NAT. A quotes the session; A, B and C attach (a seat each, publishing streams
    1, 2 and 3, each subscribed to the two others) and V attaches receive-only (subscribed to all three); A, B and C
    send a frame every 20 ms: each hears the two others, no gap past 250 ms, V hears all three and sends nothing. B's
    access link lossy (3 % loss, 75 ± 15 ms, both ways) for 20 s: at least 90 % of each publisher's frames still
    arrive, both ways. B cut (its router forwards no UDP) for 4 s: A and C never stop hearing each other; B's seat
    holds and it hears both again within 5 s of the cut's end; B takes its seat again, the old one replaced, and hears
    both within 5 s, and they hear it. B cut again for 8 s (`long_cut_8s`): its seat is kept at both ends (inside Amp's
    15 s unanswered-send window), it hears both again within 5 s, and they hear it. V vanishes (killed after the clean
    window): the node lets its seat go within 20 s (the window, its 2 s grace and a sweep; 55 s on a released node
    before pp-cpp-amp v9.6.0, the hot link's window). When every seat detaches, the node holds no seat and no
    session."""
    ip = public_node(s)
    node = s.server("node", "node", ip, "pp-node", {"PP_NODE_CAP_MEDIA_RELAY": "1"})
    node.start()
    s.results["node"] = node.peer_id
    behind_nat(s, "a", 1, "a", "symmetric")
    behind_nat(s, "b", 2, "b", "symmetric")
    behind_nat(s, "c", 3, "a", "cone")
    behind_nat(s, "v", 4, "b", "cone")
    seed = node.multiaddr()
    a, b, c, v = (s.client(name, name, "--seed", seed) for name in ("a", "b", "c", "v"))
    publishers = {"a": 1, "b": 2, "c": 3}
    seats = {"a": a, "b": b, "c": c}
    session = f"n3-{s.name}"

    quote = a.do("media_quote", node=node.peer_id, session=session, participants=4)
    s.results["quote"] = quote
    s.expect("A quotes the session", quote.get("ok") and quote.get("quote"), quote)

    def attach(seat, **extra):
        """A seat in the session, publishing its stream (V: 4, never sent) and subscribed to the others'."""
        others = [stream for name, stream in publishers.items() if name != seat.name]
        return seat.do("media_attach", node=node.peer_id, session=session, participants=4,
                       stream=publishers.get(seat.name, 4), subscribe=others, **extra)

    for seat in (a, b, c):
        attached = attach(seat)
        s.expect(f"{seat.name.upper()} attaches (a seat)", attached.get("ok"), attached)
    viewer = attach(v, receive_only=True)
    s.expect("V attaches receive-only (a viewer)", viewer.get("ok"), viewer)
    a.do("media_subscribe", streams=[4])  # V's stream: nothing may come on it
    for seat in seats.values():
        sending = seat.do("media_send", interval_ms=MEDIA_INTERVAL_MS)
        s.expect(f"{seat.name.upper()} sends a frame every {MEDIA_INTERVAL_MS} ms", sending.get("ok"), sending)
    s.expect("a receive-only seat refuses to send", not v.do("media_send", interval_ms=MEDIA_INTERVAL_MS).get("ok"), "")
    m = node.metrics()
    s.results["seats_attached"] = {"participants": metric(m, "pp_media_relay_participants"),
                                   "sessions": metric(m, "pp_media_relay_sessions")}
    s.expect("the node holds four seats in one session",
             s.results["seats_attached"] == {"participants": 4, "sessions": 1}, s.results["seats_attached"])

    time.sleep(1)  # each data lane open, the first frames through
    clean = media_window([a, b, c, v], 5)
    s.results["clean"] = clean
    for name, seat in seats.items():
        for other, stream in publishers.items():
            if other == name:
                continue
            got, sent = heard(clean[name], stream), clean[other].get("tx", 0)
            s.expect(f"{name.upper()} hears {other.upper()}: its frames, no gap past {MEDIA_MAX_GAP_MS} ms",
                     sent > 0 and got.get("frames", 0) >= MEDIA_LOSSY_SHARE * sent
                     and 0 < got.get("max_gap_ms", 0) <= MEDIA_MAX_GAP_MS, {"heard": got, "sent": sent})
    for other, stream in publishers.items():
        got, sent = heard(clean["v"], stream), clean[other].get("tx", 0)
        s.expect(f"V hears {other.upper()}", sent > 0 and got.get("frames", 0) >= MEDIA_LOSSY_SHARE * sent,
                 {"heard": got, "sent": sent})
    s.expect("V sends nothing: A hears nothing on its stream",
             clean["v"].get("tx") == 0 and not heard(clean["a"], 4).get("frames"), clean["v"])
    # V vanishes (its process killed: no detach, no close): the node lets its seat go once its link to V is judged dead
    # (the node sends V the others' frames, so its own Amp decides); the time is kept.
    v.proc.kill()
    v.proc.wait()
    v_killed = time.monotonic()
    bound = vanished_seat_s(s)
    released = until(lambda: metric(node.metrics(), "pp_media_relay_participants") == 3, bound)
    s.results["v_seat_released_s"] = round(time.monotonic() - v_killed, 1) if released else None
    s.expect(f"the node lets V's vanished seat go within {bound} s", released,
             {"participants": metric(node.metrics(), "pp_media_relay_participants"),
              "since_v_killed_s": round(time.monotonic() - v_killed, 1)})

    # B's access link lossy, both ways.
    impair(s, "b", "r2", LOSSY)
    lossy = media_window([a, b, c], MEDIA_LOSSY_S)
    clear_impairment("b", "r2")
    s.results["lossy"] = lossy
    for name, other in (("b", "a"), ("b", "c"), ("a", "b"), ("c", "b")):
        got, sent = heard(lossy[name], publishers[other]), lossy[other].get("tx", 0)
        s.expect(f"B lossy {MEDIA_LOSSY_S} s: {name.upper()} hears at least {MEDIA_LOSSY_SHARE:.0%} of "
                 f"{other.upper()}'s frames", sent > 0 and got.get("frames", 0) >= MEDIA_LOSSY_SHARE * sent,
                 {"heard": got, "sent": sent})

    # B cut: its router forwards nothing for 4 s, well inside Amp's unanswered-send window (15 s), so neither end,
    # sending and hearing nothing back, probes the link yet: the seat holds and its frames come back on their own. B
    # then takes its seat again, as an app does after a gap.
    for seat in (a, c):
        seat.do("media_stats")
    subprocess.run(["ip", "netns", "exec", "r2", "nft", "-f", "-"], input=UDP_CUT, text=True, check=True)
    time.sleep(MEDIA_CUT_S)
    during = {seat.name: seat.do("media_stats") for seat in (a, c)}
    s.results["during_cut"] = during
    for name, other in (("a", "c"), ("c", "a")):
        got, sent = heard(during[name], publishers[other]), during[other].get("tx", 0)
        s.expect(f"B cut {MEDIA_CUT_S} s: {name.upper()} never stops hearing {other.upper()}",
                 sent > 0 and got.get("frames", 0) >= MEDIA_LOSSY_SHARE * sent
                 and 0 < got.get("max_gap_ms", 0) <= MEDIA_MAX_GAP_MS, {"heard": got, "sent": sent})
    subprocess.run(["ip", "netns", "exec", "r2", "nft", "delete", "table", "inet", "cut"], check=True)
    resumed = hears_again(b, [publishers["a"], publishers["c"]], MEDIA_REATTACH_MS / 1000)
    s.results["b_after_cut"] = resumed
    s.expect(f"after the cut B's seat holds, and it hears A and C again within {MEDIA_REATTACH_MS / 1000:.0f} s",
             resumed["attached"] and not resumed["ended"] and all(resumed["frames"].values()), resumed)
    again = attach(b)
    s.expect("B takes its seat again (the old one replaced)", again.get("ok"), again)
    until(lambda: all(heard(b.do("media_stats"), publishers[o]).get("heard_ms", -1) >= 0 for o in ("a", "c")),
          MEDIA_REATTACH_MS / 1000 + 2)
    back = b.do("media_stats")
    s.results["b_back"] = back
    for other in ("a", "c"):
        got = heard(back, publishers[other])
        s.expect(f"B hears {other.upper()} within {MEDIA_REATTACH_MS / 1000:.0f} s of attaching again",
                 0 <= got.get("heard_ms", -1) <= MEDIA_REATTACH_MS, got)
    time.sleep(1)
    after = {seat.name: seat.do("media_stats") for seat in (a, c)}
    for name in ("a", "c"):
        s.expect(f"{name.upper()} hears B again", heard(after[name], 2).get("frames", 0) > 0, heard(after[name], 2))

    # B's replaced seat is not counted twice (V's was let go above).
    s.expect("B's replaced seat counted once: three seats",
             until(lambda: metric(node.metrics(), "pp_media_relay_participants") == 3, 2),
             {"participants": metric(node.metrics(), "pp_media_relay_participants")})

    # B cut for 8 s: still inside the unanswered-send window at both ends (pp-cpp-amp v9.7.0: 15 s, the same for every
    # role), so neither B nor the node drops the link: the seat is kept and the frames come back on their own. (With
    # v9.6.0's 5 s window B's own Amp dropped it at about 7 s.)
    cut = long_cut(node, b, "r2", [publishers["a"], publishers["c"]], [a, c], publishers["b"])
    s.results["long_cut_8s"] = cut
    s.expect(f"B cut {MEDIA_LONG_CUT_S} s: its seat is kept at both ends", cut["seat_kept"], cut)
    s.expect(f"after the {MEDIA_LONG_CUT_S} s cut B hears A and C again within {MEDIA_REATTACH_MS / 1000:.0f} s",
             all(cut["after"]["frames"].values()), cut["after"])
    for name in ("a", "c"):
        s.expect(f"after the {MEDIA_LONG_CUT_S} s cut {name.upper()} hears B again", cut["others_heard"][name] > 0,
                 cut["others_heard"])

    for seat in (a, b, c):
        seat.do("media_detach")
    gone = until(lambda: (lambda m: (metric(m, "pp_media_relay_participants"),
                                     metric(m, "pp_media_relay_sessions")))(node.metrics()) == (0, 0), 10)
    m = node.metrics()
    s.results["metrics"] = {
        "participants_after": metric(m, "pp_media_relay_participants"),
        "sessions_after": metric(m, "pp_media_relay_sessions"),
        "quotes_issued": metric(m, "pp_media_relay_quotes_total", result="issued"),
        "attaches_ok": metric(m, "pp_media_relay_attaches_total", result="ok"),
        "attaches_refused": metric(m, "pp_media_relay_attaches_total", result="refused"),
        "frames_received": metric(m, "pp_media_relay_frames_total", direction="received"),
        "frames_forwarded": metric(m, "pp_media_relay_frames_total", direction="forwarded"),
        "dropped": {dict(l).get("reason"): x for (n, l), x in m.items()
                    if n == "pp_media_relay_dropped_frames_total" and x},
    }
    s.expect("every seat detached: the node holds no seat and no session", gone, s.results["metrics"])
    s.expect("the node counted the seats and forwarded the frames",
             s.results["metrics"]["attaches_ok"] >= 5 and s.results["metrics"]["frames_forwarded"] > 0,
             s.results["metrics"])


def media_publishers(s):
    """N3-pub — pp-cpp-mesh v13.5's `publishers` (the relay tells a seat who publishes in its session), across versions.
    N3's node; A and B behind symmetric NATs, C and a late seat D behind cone NATs, publishing streams 1, 2, 3 (D: 4,
    never sent), each subscribed to the others'. A seat whose mesh has the op offers it in its quote; a node that has it
    answers it (`publishers` true), one before it does not (false), and an old seat says nothing of it if its mesh is
    before v13.5 (since then it offers and is answered as a current seat). Where answered:
    nobody told of anyone before a frame; B's stream joins at A and C on its first frame (within 2 s of B starting), and
    never at B; then A's and C's; D, attaching late, is told the full set at once; B's detach is told as a leave. Where
    not: nothing is ever told and nobody waits. Either way the frames flow, the old seat's subscribed frames too. C
    vanishes (killed, no detach): the node releases its seat, and A and D hear its stream leave, within 20 s (Amp's
    15 s unanswered-send window, its 2 s grace and a sweep; on a released node before pp-cpp-amp v9.6.0 within 55 s, a
    hot link's window, 2.5 × Amp's 20 s keepalive; the times are kept). Nothing is left when the seats go."""
    ip = public_node(s)
    node = s.server("node", "node", ip, "pp-node", {"PP_NODE_CAP_MEDIA_RELAY": "1"})
    node.start()
    # A released node answers publishers from 11.0.0 on (pp-cpp-mesh v14); 10.1.0's mesh (v10.2) is before v13.5.
    major = released_major(node)
    node_old = node.released and (major is None or major < 11)
    s.results["node_answers_publishers"] = not node_old
    s.results["node"] = node.peer_id
    behind_nat(s, "a", 1, "a", "symmetric")
    behind_nat(s, "b", 2, "b", "symmetric")
    behind_nat(s, "c", 3, "a", "cone")
    behind_nat(s, "d", 4, "b", "cone")
    seed = node.multiaddr()
    a, b, c, d = (s.client(name, name, "--seed", seed) for name in ("a", "b", "c", "d"))
    streams = {"a": 1, "b": 2, "c": 3, "d": 4}
    session = f"n3pub-{s.name}"

    def attach(seat):
        others = [stream for name, stream in streams.items() if name != seat.name]
        return seat.do("media_attach", node=node.peer_id, session=session, participants=4, stream=streams[seat.name],
                       subscribe=others)

    log = {name: [] for name in streams}  # every publishers change each seat was told

    def told(seat, stats=None):
        """What `seat` holds of who publishes (None: its mesh has no `publishers`, an old seat); the changes it was
        told are kept in `log`."""
        stats = stats or seat.do("media_stats")
        log[seat.name] += stats.get("publisher_events") or []
        return set(stats["publishers"]) if "publishers" in stats else None

    answered = {}
    for seat in (a, b, c):
        attached = attach(seat)
        s.results[f"{seat.name}_attach"] = attached
        s.expect(f"{seat.name.upper()} attaches", attached.get("ok"), attached)
        answered[seat.name] = attached.get("publishers")  # None: an old seat's mesh has no publishers
        # An old seat whose mesh is before v13.5 says nothing of publishers. One since (the pin before the last mesh
        # move, from v13.5 on) offers it and is answered as a current seat is.
        if not (s.versions.get(seat.name) == "old-seat" and "publishers" not in attached):
            s.expect(f"{seat.name.upper()}'s quote answers publishers {not node_old}"
                     f" ({'a node before v13.5' if node_old else 'the node reads it'})",
                     attached.get("publishers") is (not node_old), attached)
    hearing = [x for x in (a, c) if answered.get(x.name)]  # the seats the relay tells
    time.sleep(1)
    for seat in (a, b, c):
        held = told(seat)
        if held is not None:
            s.expect(f"before any frame {seat.name.upper()} is told of no publisher", not held and not log[seat.name],
                     {"held": sorted(held), "events": log[seat.name]})

    began = time.monotonic()
    s.expect("B sends", b.do("media_send", interval_ms=MEDIA_INTERVAL_MS).get("ok"), "")
    for seat in hearing:
        joined = until(lambda: 2 in (told(seat) or set()), 2)
        s.results[f"{seat.name}_heard_b_join_s"] = round(time.monotonic() - began, 2) if joined else None
        s.expect(f"{seat.name.upper()} hears B's stream join on its first frame (within 2 s)", joined,
                 s.results[f"{seat.name}_heard_b_join_s"])
    for seat in (a, c):
        s.expect(f"{seat.name.upper()} sends", seat.do("media_send", interval_ms=MEDIA_INTERVAL_MS).get("ok"), "")
    want = {"a": {2, 3}, "b": {1, 3}, "c": {1, 2}}
    time.sleep(1)
    for seat in (a, b, c):
        held = told(seat)
        s.results[f"{seat.name}_publishers"] = None if held is None else sorted(held)
        if held is None:
            continue
        expected = want[seat.name] if answered.get(seat.name) else set()
        s.expect(f"{seat.name.upper()} is told {sorted(expected) or 'nothing'}, never its own stream",
                 held == expected and all(e.get("stream") != streams[seat.name] for e in log[seat.name]),
                 {"held": sorted(held), "events": log[seat.name]})

    window = media_window([a, b, c], 3)
    s.results["window"] = window
    for seat in (a, b, c):
        told(seat, window[seat.name])
    for name in ("a", "b", "c"):
        for other in ("a", "b", "c"):
            if other == name:
                continue
            got, sent = heard(window[name], streams[other]), window[other].get("tx", 0)
            s.expect(f"{name.upper()} hears {other.upper()}'s frames (at least {MEDIA_LOSSY_SHARE:.0%})",
                     sent > 0 and got.get("frames", 0) >= MEDIA_LOSSY_SHARE * sent, {"heard": got, "sent": sent})

    late = attach(d)
    s.expect("D attaches late", late.get("ok"), late)
    if late.get("publishers"):
        full = until(lambda: told(d) == {1, 2, 3}, 1)
        s.expect("D is told the full set at its attach: 1, 2, 3, as joins", full
                 and all(e.get("joined") for e in log["d"]), {"held": sorted(told(d)), "events": log["d"]})

    b.do("media_detach")
    for seat in hearing + ([d] if late.get("publishers") else []):
        left = until(lambda: 2 not in (told(seat) or set()), 2)
        s.expect(f"{seat.name.upper()} hears B's stream leave with its detach",
                 left and {"stream": 2, "joined": False} in [{k: e.get(k) for k in ("stream", "joined")}
                                                            for e in log[seat.name]], log[seat.name])
    s.results["told"] = log
    for seat in (a, c, d):
        held = told(seat)
        if held is not None and not answered.get(seat.name, late.get("publishers")):
            s.expect(f"{seat.name.upper()} was told nothing, all along", not held and not log[seat.name],
                     log[seat.name])

    # C vanishes (its process killed: no detach, no close). The node releases its seat once its link to C is judged
    # dead, and the seats the relay tells hear its stream leave then; both times are kept.
    listening = [x for x in (a, d) if answered.get(x.name, late.get("publishers"))]
    seats_before = metric(node.metrics(), "pp_media_relay_participants")
    c.proc.kill()
    c.proc.wait()
    killed = time.monotonic()
    vanished = {"seats_before": seats_before, "released_s": None,
                **{f"{x.name}_heard_leave_s": None for x in listening}}
    bound = vanished_seat_s(s)
    while time.monotonic() - killed < bound + 5:
        now = round(time.monotonic() - killed, 1)
        if vanished["released_s"] is None and \
                metric(node.metrics(), "pp_media_relay_participants") == seats_before - 1:
            vanished["released_s"] = now
        for x in listening:
            if vanished[f"{x.name}_heard_leave_s"] is None:
                held = told(x)
                if held is not None and 3 not in held:
                    vanished[f"{x.name}_heard_leave_s"] = now
        if all(v is not None for v in vanished.values()):
            break
        time.sleep(0.5)
    s.results["vanished_c"] = vanished
    s.expect(f"C vanished: the node releases its seat within {bound} s",
             vanished["released_s"] is not None and vanished["released_s"] <= bound, vanished)
    for x in listening:
        took = vanished[f"{x.name}_heard_leave_s"]
        s.expect(f"C vanished: {x.name.upper()} hears its stream leave within {bound} s",
                 took is not None and took <= bound
                 and {"stream": 3, "joined": False} in [{k: e.get(k) for k in ("stream", "joined")}
                                                        for e in log[x.name]], vanished)

    for seat in (a, d):
        seat.do("media_detach")
    gone = until(lambda: (lambda m: (metric(m, "pp_media_relay_participants"),
                                     metric(m, "pp_media_relay_sessions")))(node.metrics()) == (0, 0), 10)
    s.expect("every seat gone: the node holds no seat and no session", gone, "")


# N9's numbers (projects/store PHASES step 8). The node's budget is the smallest it takes (node.store.max_total_bytes);
# the blob spans four chunks, so a get asks every chunk the client keeps in flight at once (pp-cpp-core's 4).
STORE_BUDGET = 16 * 1024 * 1024
STORE_BLOB = 3 * 1024 * 1024 + 7
STORE_BIG = 14 * 1024 * 1024
# A device sized for bulk (a server's socket buffer, pp-cpp-mesh's kServerUdpBufferBytes); the other devices keep the
# OS's default, as an app's mesh binds a device that serves no one (README § What it found).
STORE_DEVICE_BUFFER = 8 * 1024 * 1024
STORE_VERDICT_S = 90  # K's reach climb: its first verdict


def port_forward(router, lan_ip):
    """A home router's port forward: UDP PORT on its WAN address to `lan_ip` (made by `behind_nat`)."""
    rules = (
        "table ip nat {\n"
        "  chain pre {\n"
        "    type nat hook prerouting priority -100;\n"
        f'    iifname "wan" udp dport {PORT} dnat to {lan_ip}:{PORT}\n'
        "  }\n"
        "}\n"
    )
    subprocess.run(["ip", "netns", "exec", router, "nft", "-f", "-"], input=rules, text=True, check=True)


def store(s):
    """N9 — the store on a node relay (projects/store). A public pp-node P (circuit relay on). The store's node H, a
    pp-node-plus behind a symmetric NAT with a port forward: devices reach it on its router's address. Owned by O: O
    behind a cone NAT with a socket sized for bulk, I (an invitee) behind another with the OS's default. O holds a blob
    of four chunks and puts it; O gets it back, every byte matching; I holds the same blob without an upload and gets
    it with the OS's default socket buffer. A hold past H's budget:
    store_unavailable full. /status's store and /metrics' pp_store_* count the blob once; after a restart O gets it
    again. A second, K, behind a symmetric NAT without a forward, is reached only through P and parks there; C
    (an invitee at K, behind a symmetric NAT) reaches it through P (Amp nested in a circuit: a carrier link), where the
    store is not served (relayed) and a hold that needs an upload and a get are refused store_unavailable relayed; K's
    /status says it is reached through a public node, and its list that friends reach it by punching."""
    p_ip = public_node(s)
    p = s.server("p", "node", p_ip, "pp-node", {"PP_NODE_CAP_CIRCUIT_RELAY": "1"})
    p.start()
    h_lan, h_wan = behind_nat(s, "h", 1, "a", "symmetric")
    port_forward("r1", h_lan)
    k_lan, _ = behind_nat(s, "k", 5, "b", "symmetric")
    behind_nat(s, "o", 2, "b", "cone")
    behind_nat(s, "i", 3, "a", "cone")
    behind_nat(s, "c", 4, "b", "symmetric")
    store_env = {
        "PP_NODE_RELAY_ENABLED": "1",
        "PP_NODE_BOOTSTRAP_PEERS": p.multiaddr(),
        "PP_NODE_STORE_MAX_TOTAL_BYTES": str(STORE_BUDGET),
        "PP_NODE_STORE_DISK_RESERVE_BYTES": "0",
    }
    h = s.server("h", "h", h_lan, "pp-node-plus", store_env)
    k = s.server("k", "k", k_lan, "pp-node-plus", store_env)
    o = s.client("o", "o", "--udp-receive-buffer-bytes", str(STORE_DEVICE_BUFFER))
    i = s.client("i", "i")
    c = s.client("c", "c")

    operator_key = os.path.join(s.out, f"{s.name}-operator.key")
    if os.path.exists(operator_key):
        os.remove(operator_key)
    for node in (h, k):
        code = node.operator("self-certify", "--operator-key", operator_key, "--owner", o.account)
        s.expect(f"the operator self-certifies {node.name.upper()}, owner O", code == 0, code)
        node.start()
    relay = h.peer_id
    for device in (o, i):
        device.do("endpoint", peer=relay, multiaddr=addr(relay, h_wan))
    for device in (o, c):
        device.do("endpoint", peer=p.peer_id, multiaddr=p.multiaddr())

    ident = o.do("relay_identity", node=relay)
    relay_id = ident.get("relay_id")
    s.expect("O reaches H on its router's forward: relay_identity", ident.get("ok"), ident)
    if not relay_id:
        return
    o.do("card", owned_relays=[relay_id])
    s.expect("O registers at H", o.do("relay_register", node=relay).get("ok"), "")
    invite = o.do("invite", **{"for": i.account})
    i.do("relay_identity", node=relay)
    joined = i.do("relay_register", node=relay, invite=invite.get("invite"))
    s.expect("I registers at H with O's invite", joined.get("ok"), joined)

    listed = o.do("store_list", node=relay)
    usage = listed.get("usage") or {}
    s.expect("O's list at H: served on its direct link; H's reach verified direct",
             listed.get("ok") and usage.get("serving") and usage.get("reach") == "direct", listed)
    held = o.do("store_hold", node=relay, size=STORE_BLOB, salt=1)
    s.expect("O holds a blob of four chunks: pending, every chunk needed",
             held.get("ok") and held.get("state") == "pending" and held.get("need_count") == 4, held)
    put = o.do("store_put", node=relay, size=STORE_BLOB, salt=1)
    s.expect("O puts it: complete", put.get("ok") and put.get("complete"), put)
    got = o.do("store_get", node=relay, size=STORE_BLOB, salt=1)
    s.expect("O gets it back: every byte matches", got.get("ok") and got.get("matches"), got)
    s.results["o_put_ms"], s.results["o_get_ms"] = put.get("ms"), got.get("ms")

    again = i.do("store_hold", node=relay, size=STORE_BLOB, salt=1)
    s.expect("I holds the same blob: complete, no upload", again.get("ok") and again.get("state") == "complete", again)
    # The OS's default receive buffer, as an app's mesh binds: since pp-cpp-amp v9.10.0 a Bulk burst is paced to it
    # (README § What it found); before, this get stalled and closed at about 10 s.
    default_get = i.do("store_get", node=relay, size=STORE_BLOB, salt=1, timeout=60)
    s.results["get_with_default_buffer"] = {key: default_get.get(key) for key in ("ok", "matches", "ms", "error")}
    s.expect("I gets it with the OS's default socket buffer within 5 s, every byte",
             default_get.get("ok") and default_get.get("matches") and default_get.get("ms", 1e9) <= 5000, default_get)

    full = i.do("store_hold", node=relay, size=STORE_BIG, salt=3)
    s.expect("I's hold past H's budget: store_unavailable full",
             full.get("code") == "store_unavailable" and full.get("reason") == "full", full)

    shown = h.status().get("store") or {}
    s.expect("/status: the store on, one blob, its bytes once, of the budget",
             shown.get("on") and shown.get("blobs") == 1 and shown.get("bytes") == STORE_BLOB
             and shown.get("budget_bytes") == STORE_BUDGET, shown)
    m = h.metrics()
    s.expect("pp_store_blobs{state=complete} 1, pp_store_bytes the blob once, two holds until released",
             metric(m, "pp_store_blobs", state="complete") == 1 and metric(m, "pp_store_bytes") == STORE_BLOB
             and metric(m, "pp_store_holds", kind="until_released") == 2,
             {key: metric(m, key) for key in ("pp_store_blobs", "pp_store_bytes", "pp_store_holds")})

    code, seconds = h.stop()
    s.expect("H stops in order on SIGTERM", code == 0 and seconds <= 10, {"exit": code, "seconds": seconds})
    h.start()
    after = o.do("store_get", node=relay, size=STORE_BLOB, salt=1)
    s.expect("after a restart O gets it again, every byte", after.get("ok") and after.get("matches"), after)

    # K, reachable only through P: neither its own address nor a router mapping reaches it (pp-cpp-mesh v14.4's
    # dial-back comes from a socket of its own), so it parks on P, its seed (the node's hop policy).
    relayed = s.results["k_relayed"] = {}
    said = until(lambda: (lambda st: st if st.get("path") == "relayed" else None)(k.status()),
                 STORE_VERDICT_S, step=1) or k.status()
    relayed["status"] = {key: said.get(key)
                         for key in ("path", "reason", "relays", "reach", "dial_back_dialed", "dial_back_observed")}
    s.expect(f"K's /status within {STORE_VERDICT_S} s: relayed through P, \"Reachable through a public node.\"",
             said.get("path") == "relayed" and p.peer_id in (said.get("relays") or [])
             and (said.get("reach") or {}).get("answer") == "public_node", relayed["status"])
    relayed["p_reservations"] = metric(p.metrics(), "pp_circuit_relay_reservations")
    for device in (o, c):
        carried = device.do("carrier", node=p.peer_id, to=k.peer_id, timeout_ms=15000)
        s.expect(f"{device.name.upper()} reaches K through P: a carrier link",
                 carried.get("ok") and carried.get("links") == ["carrier"], carried)
    k_ident = c.do("relay_identity", node=k.peer_id)
    s.expect("C reads K's identity over the carrier", k_ident.get("ok"), k_ident)
    s.expect("O, K's owner, registers there over the carrier", o.do("relay_register", node=k.peer_id).get("ok"), "")
    invite = o.do("invite", **{"for": c.account}, relay=k_ident.get("relay_id", ""))
    joined = c.do("relay_register", node=k.peer_id, invite=invite.get("invite"))
    s.expect("C registers at K with O's invite, over the carrier", joined.get("ok"), joined)
    over = c.do("store_list", node=k.peer_id)
    usage = over.get("usage") or {}
    s.expect("C's list over the carrier: not served there (relayed); K reached by punching (punch_only)",
             over.get("ok") and not usage.get("serving") and usage.get("why_not") == "relayed"
             and usage.get("reach") == "punch_only", over)
    pending = c.do("store_hold", node=k.peer_id, size=STORE_BLOB, salt=1)
    s.expect("C's hold that needs an upload, over the carrier: store_unavailable relayed",
             pending.get("code") == "store_unavailable" and pending.get("reason") == "relayed", pending)
    refused = c.do("store_get", node=k.peer_id, size=STORE_BLOB, salt=1)
    s.expect("C's get over the carrier: store_unavailable relayed",
             refused.get("code") == "store_unavailable" and refused.get("reason") == "relayed", refused)
    shown = k.status().get("store") or {}
    s.expect("K's /status: store on, nothing held", shown.get("on") and shown.get("blobs") == 0, shown)


# The presets (docs/PRESETS.md): the files as the release carries them, mounted by run.sh.
PRESETS_DIR = "/lab/presets"
# What a parent gives a preset for its members' files (the preset leaves it to the parent), and a blob of two chunks.
PRESET_STORE_BUDGET = 64 * 1024 * 1024
PRESET_BLOB = 1024 * 1024 + 7
# The node hands its media relay the members' devices each minute of its run loop (and at start): a member registered
# after the start is served within that minute; the margin is the lab's.
MEMBERS_SERVED_S = 75


def preset_node(s, preset):
    """The public pp-node-plus started on `preset`'s file, as a parent starts it: the file, the space for members' files,
    and its own folder and ports (PpNode). Self-certified with owner O. The node, O, an invitee I, and strangers S and A
    (each device behind a NAT of its own)."""
    ip = public_node(s)
    node = s.server("node", "node", ip, "pp-node-plus", {
        "PP_CONFIG": os.path.join(PRESETS_DIR, f"{preset}.json"),
        "PP_NODE_STORE_MAX_TOTAL_BYTES": str(PRESET_STORE_BUDGET),
    })
    behind_nat(s, "o", 1, "a", "cone")
    behind_nat(s, "i", 2, "b", "symmetric")
    behind_nat(s, "s", 3, "a", "symmetric")
    behind_nat(s, "x", 4, "b", "cone")
    o = s.client("o", "o")
    i = s.client("i", "i")
    stranger = s.client("s", "s")
    other = s.client("x", "x")
    operator_key = os.path.join(s.out, f"{s.name}-operator.key")
    if os.path.exists(operator_key):
        os.remove(operator_key)
    code = node.operator("self-certify", "--operator-key", operator_key, "--owner", o.account)
    s.expect("the operator self-certifies the relay, owner O", code == 0, code)
    node.start()
    for device in (o, i, stranger, other):
        device.do("endpoint", peer=node.peer_id, multiaddr=node.multiaddr())
    return node, o, i, stranger, other


def preset_members(s, node, o, i):
    """O registers, I registers with O's invite, a stranger is not let in; O sends I mail; I keeps a file and gets it
    back. The relay's id (None: it was not read)."""
    relay = node.peer_id
    ident = o.do("relay_identity", node=relay)
    relay_id = ident.get("relay_id")
    s.expect("O reads the relay's identity: owner O", ident.get("ok") and ident.get("owner") == o.account, ident)
    if not relay_id:
        return None
    o.do("card", owned_relays=[relay_id])
    s.expect("O registers", o.do("relay_register", node=relay).get("ok"), "")
    i.do("relay_identity", node=relay)
    # I's card, sent with its registration as an app's account sends it: it lists I's device, which the node's media
    # relay then serves as a member's.
    i.do("card", owned_relays=[])
    invite = o.do("invite", **{"for": i.account})
    joined = i.do("relay_register", node=relay, invite=invite.get("invite"))
    s.expect("I registers with O's invite", joined.get("ok"), joined)
    grant = i.do("grant", to=o.account)
    sent = o.do("send", node=relay, to=i.account, size=300, grant=grant.get("grant"))
    s.expect("O sends I mail: 200", sent.get("ok"), sent)
    polled = i.do("poll", node=relay)
    s.expect("I polls it", polled.get("ok") and len(polled.get("records", [])) == 1, polled)
    held = i.do("store_hold", node=relay, size=PRESET_BLOB, salt=5)
    put = i.do("store_put", node=relay, size=PRESET_BLOB, salt=5)
    got = i.do("store_get", node=relay, size=PRESET_BLOB, salt=5)
    s.expect("I keeps a file and gets it back, every byte",
             held.get("ok") and put.get("ok") and put.get("complete") and got.get("ok") and got.get("matches"),
             {"hold": held, "put": put, "get": got})
    return relay_id


def preset_stranger_not_let_in(s, node, stranger):
    """S reads the relay's identity, as any device can, and is not let in: invite_required."""
    stranger.do("relay_identity", node=node.peer_id)
    tried = s.results["stranger_register"] = stranger.do("relay_register", node=node.peer_id)
    s.expect("S, a stranger, is not let in to the relay: invite_required", tried.get("code") == "invite_required",
             tried)


def preset_status(s, node, listed, dht):
    """/status says what the preset turned on."""
    st = node.status()
    shown = {"listed": (st.get("listed") or {}).get("value"), "dht": st.get("dht"),
             "circuit_relay": st.get("circuit_relay"), "media_relay": st.get("media_relay"),
             "helps": "help" in (st.get("dht_stats") or {}), "store_budget": (st.get("store") or {}).get("budget_bytes")}
    s.results["status"] = shown
    want = {"listed": listed, "dht": dht, "circuit_relay": dht, "media_relay": True, "helps": dht,
            "store_budget": PRESET_STORE_BUDGET}
    s.expect(f"/status: listed {listed}, DHT and its help {dht}, circuit relay {dht}, media relay on, the parent's "
             "space for files", shown == want, shown)


def preset_media(s, node, i, stranger, strangers_served):
    """I's media quote is taken once the node serves the members' devices; the stranger's is refused or taken."""
    answers = []

    def member_quote():
        answers.append(i.do("media_quote", node=node.peer_id, session=f"{s.name}-m", participants=2))
        return answers[-1] if answers[-1].get("ok") else None

    member = until(member_quote, MEMBERS_SERVED_S, step=2)
    s.results["member_media_quote"] = {"tries": len(answers), "last": answers[-1] if answers else None}
    s.expect(f"I's media quote, a member's device, is taken within {MEMBERS_SERVED_S} s", member,
             s.results["member_media_quote"])
    other = stranger.do("media_quote", node=node.peer_id, session=f"{s.name}-s", participants=2)
    s.results["stranger_media_quote"] = other
    if strangers_served:
        s.expect("a stranger's media quote is taken", other.get("ok"), other)
    else:
        s.expect("a stranger's media quote is refused (hop_refused)",
                 not other.get("ok") and other.get("code") == "hop_refused", other)


def preset_circuit(s, node, stranger, other, served):
    """A stranger parks on the node and another bridges to it: served, or refused."""
    parked = stranger.do("park", node=node.peer_id)
    s.results["stranger_park"] = parked
    if not served:
        # The node serves no circuit: its channel does not open, for a park or a bridge.
        bridge = other.do("bridge", node=node.peer_id, to=stranger.peer_id, timeout_ms=10000)
        s.results["stranger_bridge"] = bridge
        s.expect("a stranger can neither park on the node nor bridge through it",
                 not parked.get("ok") and not bridge.get("ok"), {"park": parked, "bridge": bridge})
        return
    s.expect("a stranger parks on the node", parked.get("ok"), parked)
    bridge = other.do("bridge", node=node.peer_id, to=stranger.peer_id, timeout_ms=5000)
    s.expect("another stranger bridges to it through the node", bridge.get("ok"), bridge)
    if bridge.get("ok"):
        echo = other.do("bridge_echo", tunnel=bridge["tunnel"], count=10, size=1024, timeout_ms=10000)
        s.expect("and the bridge carries bytes", echo.get("received") == 10, echo)
        other.do("bridge_close", tunnel=bridge["tunnel"])


def preset_friends(s):
    """P1 — the Friends preset (docs/PRESETS.md) on the real pp-node-plus. O registers, I with O's invite, a stranger
    S is not let in; mail and the store work for I; /status: not listed, no DHT, no circuit relay, the media relay on,
    the space for files the parent gave. I's media quote is taken (a member's device), S's is refused. S's bridge
    through the node is refused."""
    node, o, i, stranger, other = preset_node(s, "friends")
    if not preset_members(s, node, o, i):
        return
    preset_stranger_not_let_in(s, node, stranger)
    preset_status(s, node, listed=False, dht=False)
    preset_media(s, node, i, stranger, strangers_served=False)
    preset_circuit(s, node, stranger, other, served=False)


def preset_friends_for_a_while(s):
    """P2 — the Friends, for a while preset: as P1 for O and I, then O revokes I deleting what it kept: I's mail and its
    file are gone at once, and a new send to I is refused."""
    node, o, i, stranger, other = preset_node(s, "friends-for-a-while")
    if not preset_members(s, node, o, i):
        return
    preset_status(s, node, listed=False, dht=False)
    grant = i.do("grant", to=o.account)
    s.expect("O sends I a second mail", o.do("send", node=node.peer_id, to=i.account, size=200,
                                               grant=grant.get("grant")).get("ok"), "")
    revoked = o.do("invite_revoke", node=node.peer_id, account=i.account, delete_mail=True)
    s.expect("O revokes I, deleting what it kept", revoked.get("ok"), revoked)
    polled = i.do("poll", node=node.peer_id)
    s.results["after_revoke_poll"] = polled
    s.expect("I's mail is gone at once: its poll finds nothing", polled.get("ok") and not polled.get("records"),
             polled)
    got = i.do("store_get", node=node.peer_id, size=PRESET_BLOB, salt=5)
    s.results["after_revoke_get"] = got
    s.expect("I's file is gone at once: its get is refused", not got.get("ok") and "not_registered" in
             got.get("error", ""), got)
    holds = metric(node.metrics(), "pp_store_holds")
    s.expect("the store holds nothing for anyone (pp_store_holds 0)", holds == 0, holds)
    refused = o.do("send", node=node.peer_id, to=i.account, size=10, grant=grant.get("grant"))
    s.expect("a new send to I is refused", not refused.get("ok"), refused)


def preset_help_the_network(s):
    """P3 — the Help the network preset: as P1 for O and I; /status: listed, the DHT and its help on, the circuit relay
    on. I's media quote is taken and so is the stranger S's. S parks on the node and another stranger bridges to it
    through the node."""
    node, o, i, stranger, other = preset_node(s, "help-the-network")
    if not preset_members(s, node, o, i):
        return
    preset_stranger_not_let_in(s, node, stranger)
    preset_status(s, node, listed=True, dht=True)
    preset_media(s, node, i, stranger, strangers_served=True)
    preset_circuit(s, node, stranger, other, served=True)


def carrier(s):
    """NC - a carrier through a circuit relay, on its own. A public pp-node P (circuit relay on); K, a pp-node-plus
    behind a symmetric NAT without a forward, parks on P, its seed; C, a device behind a symmetric NAT, reaches K through
    P: Amp nested in a circuit, whose far leg P opens toward K (a lossy channel, pp-cpp-amp's
    `CircuitCarrierChannelPolicy`). Run between versions (`VERSIONS`), it checks that a carrier opens and carries with
    either end of that far leg older. Nothing is lost on the way, so it says nothing of a lost OPEN or OPEN_ACK. Each
    try's answer, with its `ms`, is in `summary.json` under its check."""
    p = s.server("p", "node", public_node(s), "pp-node", {"PP_NODE_CAP_CIRCUIT_RELAY": "1"})
    p.start()
    k_lan, _ = behind_nat(s, "k", 5, "b", "symmetric")
    behind_nat(s, "c", 4, "b", "symmetric")
    k = s.server("k", "k", k_lan, "pp-node-plus",
                 {"PP_NODE_RELAY_ENABLED": "1", "PP_NODE_BOOTSTRAP_PEERS": p.multiaddr()})
    c = s.client("c", "c")
    k.start()
    said = until(lambda: (lambda st: st if st.get("path") == "relayed" else None)(k.status()),
                 STORE_VERDICT_S, step=1) or k.status()
    s.expect(f"K's /status within {STORE_VERDICT_S} s: relayed through P",
             said.get("path") == "relayed" and p.peer_id in (said.get("relays") or []),
             {key: said.get(key) for key in ("path", "reason", "relays")})
    c.do("endpoint", peer=p.peer_id, multiaddr=p.multiaddr())
    for attempt in ("first", "second"):  # the second on a new far leg
        carried = c.do("carrier", node=p.peer_id, to=k.peer_id, timeout_ms=15000)
        s.expect(f"C reaches K through P: a carrier link ({attempt} try)",
                 carried.get("ok") and carried.get("links") == ["carrier"], carried)


SCENARIOS = {
    "N1": circuit_relay,
    "N1-cold": circuit_relay_cold,
    "N2": relay_role,
    "N3": media_relay,
    "N3-pub": media_publishers,
    "N9": store,
    "NC": carrier,
    "P1": preset_friends,
    "P2": preset_friends_for_a_while,
    "P3": preset_help_the_network,
}

# Run again between versions (NL004): which processes take the older side, each way round. A run whose older side
# does not exist (no pp-node-plus in that release, no older client) is skipped, and the log says so.
VERSIONS = {
    "N1": [{"node": "old"}, {"a": "old"}, {"a": "old", "b": "old"}],
    # Each end holds A's link warm on its own (pp-cpp-mesh v13.4): a new device with an older node, and the other way.
    "N1-cold": [{"node": "old"}, {"a": "old"}],
    "N2": [{"node": "old"}, {"i": "old"}, {"o": "old"}],
    # "old-seat": the lab client of this commit built at an older pp-cpp-mesh pin (--old-seat), a device whose mesh is
    # behind the node's.
    "N3": [{"node": "old"}, {"b": "old"}, {"b": "old-seat"}],
    # pp-cpp-mesh v13.5's publishers: the released node (before 11.0.0 it answers none; since, as this build does), a
    # seat before it (it offers none).
    "N3-pub": [{"node": "old"}, {"b": "old-seat"}],
    # Either end of a carrier's far leg older: K, which answers its OPEN, or P, which sends it. C is this commit's (its
    # `carrier` command).
    "NC": [{"k": "old"}, {"p": "old"}],
}

SCENARIO_EDITION = {"N1": "pp-node", "N1-cold": "pp-node", "N2": "pp-node-plus", "N3": "pp-node", "N3-pub": "pp-node",
                    "N9": "pp-node-plus", "P1": "pp-node-plus", "P2": "pp-node-plus", "P3": "pp-node-plus"}

# The nodes a scenario seats besides "node", with their editions: an older one comes from --old-node, as "node" does.
SCENARIO_SERVERS = {"NC": {"p": "pp-node", "k": "pp-node-plus"}}


def older_side_missing(base, versions, args):
    """Why a version run cannot run here (None: it can)."""
    servers = {"node": SCENARIO_EDITION[base]} if base in SCENARIO_EDITION else {}
    servers.update(SCENARIO_SERVERS.get(base, {}))
    for name, edition in servers.items():
        if versions.get(name) == "old" and not (args.old_node and os.path.exists(os.path.join(args.old_node, edition))):
            return f"no older {edition}"
    if any(v == "old" for k, v in versions.items() if k not in servers) and not args.old_client:
        return "no older pp-node-lab-client"
    if "old-seat" in versions.values() and not args.old_seat:
        return "no pp-node-lab-client at an older mesh pin"
    return None


def version_tag(name, versions):
    """A version run's name: N1@old-node, N1@old-a-b, N3@old-seat-b."""
    parts = []
    for side in ("old", "old-seat"):
        names = sorted(k for k, v in versions.items() if v == side)
        if names:
            parts.append(side + "-" + "-".join(names))
    return name + "@" + "-".join(parts)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, help="pp-node, pp-node-plus and pp-node-lab-client of this build")
    parser.add_argument("--old-node", help="a released pp-node (and pp-node-plus) folder: the version runs")
    parser.add_argument("--old-client", help="pp-node-lab-client built at a release tag: the version runs")
    parser.add_argument("--old-seat", help="this commit's pp-node-lab-client built at an older pp-cpp-mesh pin "
                        "(build_old_seat.sh): the version runs' \"old-seat\" side")
    parser.add_argument("--out", required=True)
    parser.add_argument("--repeat", type=int, default=1, help="run each scenario this many times; every run must pass")
    parser.add_argument("scenarios", nargs="*")
    args = parser.parse_args()
    names = args.scenarios or list(SCENARIOS)
    runs = []
    for name in names:
        if name not in SCENARIOS:
            print(f"unknown scenario {name}", flush=True)
            return 2
        for i in range(args.repeat):
            runs.append((name if args.repeat == 1 else f"{name}#{i + 1}", name, None))
        if args.old_node or args.old_client or args.old_seat:
            for versions in VERSIONS.get(name, []):
                tag = version_tag(name, versions)
                why = older_side_missing(name, versions, args)
                if why:
                    print(f"{tag}: not run ({why})", flush=True)
                    continue
                for i in range(args.repeat):
                    runs.append((tag if args.repeat == 1 else f"{tag}#{i + 1}", name, versions))
    summary = {}
    for run_name, base, versions in runs:
        s = NodeScenario(run_name.replace("#", "-").replace("@", "-"), args.bin, args.out, old_node=args.old_node,
                         old_client=args.old_client, versions=versions, old_seat=args.old_seat)
        began = time.monotonic()
        try:
            SCENARIOS[base](s)
        except Exception:  # a scenario that breaks is a failure, with its trace
            s.failures.append(traceback.format_exc().strip().splitlines()[-1])
        finally:
            try:
                s.close()
            except Exception:  # noqa: BLE001 - teardown must not hide the run's result
                s.failures.append("teardown: " + traceback.format_exc().strip().splitlines()[-1])
        summary[run_name] = {
            "ok": not s.failures,
            "seconds": round(time.monotonic() - began, 1),
            "versions": versions or {},
            "failures": s.failures,
            "results": s.results,
        }
        print(f"{run_name}: {'ok' if not s.failures else 'FAILED'} ({summary[run_name]['seconds']} s)", flush=True)
        for failure in s.failures:
            print(f"  {failure}", flush=True)
    with open(os.path.join(args.out, "summary.json"), "w") as f:
        json.dump(summary, f, indent=2, default=str)
    # The container runs as root: what it wrote goes to whoever owns the output folder.
    owner = os.stat(args.out)
    sh(f"chown -R {owner.st_uid}:{owner.st_gid} {args.out}")
    return 0 if all(r["ok"] for r in summary.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
