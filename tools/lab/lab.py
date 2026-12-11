#!/usr/bin/env python3
"""The node lab (tools/lab/README.md; projects/node-lab): what a pp-node does for others, on real sockets, NATs and time,
and between this build and released ones. Runs inside the labs' privileged container on pp-cpp-amp's lab machinery
(netlab.py, labnode.py — run.sh mounts them); exits non-zero when a scenario fails.

Each scenario builds a network shape, starts the real pp-node or pp-node-plus as an operator starts it (its
environment, its data folder, `pp-node-plus operator` for the relay's certificate) and devices (pp-node-lab-client,
one per device), and judges the node from outside (NL009): what the devices get from it, and what it reports
(/status, /metrics, its log, its data folder). A scenario in VERSIONS runs again with some processes from a released
version (--old-node, --old-client), each way round (NL004)."""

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
    (pp-node-lab-client), each from this build or, where `versions` says "old", a released one."""

    def __init__(self, name, bin_dir, out, old_node=None, old_client=None, versions=None):
        super().__init__(name, os.path.join(bin_dir, "pp-node-lab-client"), out, LabClient)
        self.bin_dir, self.old_node, self.old_client = bin_dir, old_node, old_client
        self.versions = versions or {}
        self.servers = []

    def server(self, name, ns, ip, edition="pp-node", env=None):
        released = self.versions.get(name) == "old"
        binary = os.path.join(self.old_node if released else self.bin_dir, edition)
        node = PpNode(self, name, ns, ip, binary, env or {}, released)
        self.servers.append(node)
        return node

    def client(self, name, ns, *args):
        binary = self.binary
        if self.versions.get(name) == "old":
            binary = self.old_client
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


SCENARIOS = {
    "N1": circuit_relay,
    "N1-cold": circuit_relay_cold,
    "N2": relay_role,
}

# Run again between versions (NL004): which processes take the older side, each way round. A run whose older side
# does not exist (no pp-node-plus in that release, no older client) is skipped, and the log says so.
VERSIONS = {
    "N1": [{"node": "old"}, {"a": "old"}, {"a": "old", "b": "old"}],
    # Each end holds A's link warm on its own (pp-cpp-mesh v13.4): a new device with an older node, and the other way.
    "N1-cold": [{"node": "old"}, {"a": "old"}],
    "N2": [{"node": "old"}, {"i": "old"}, {"o": "old"}],
}

SCENARIO_EDITION = {"N1": "pp-node", "N1-cold": "pp-node", "N2": "pp-node-plus"}


def older_side_missing(base, versions, args):
    """Why a version run cannot run here (None: it can)."""
    if versions.get("node") == "old":
        edition = SCENARIO_EDITION[base]
        if not args.old_node or not os.path.exists(os.path.join(args.old_node, edition)):
            return f"no older {edition}"
    if any(v == "old" for k, v in versions.items() if k != "node") and not args.old_client:
        return "no older pp-node-lab-client"
    return None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bin", required=True, help="pp-node, pp-node-plus and pp-node-lab-client of this build")
    parser.add_argument("--old-node", help="a released pp-node (and pp-node-plus) folder: the version runs")
    parser.add_argument("--old-client", help="pp-node-lab-client built at a release tag: the version runs")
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
        if args.old_node or args.old_client:
            for versions in VERSIONS.get(name, []):
                tag = name + "@old-" + "-".join(sorted(versions))
                why = older_side_missing(name, versions, args)
                if why:
                    print(f"{tag}: not run ({why})", flush=True)
                    continue
                for i in range(args.repeat):
                    runs.append((tag if args.repeat == 1 else f"{tag}#{i + 1}", name, versions))
    summary = {}
    for run_name, base, versions in runs:
        s = NodeScenario(run_name.replace("#", "-").replace("@", "-"), args.bin, args.out, old_node=args.old_node,
                         old_client=args.old_client, versions=versions)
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
