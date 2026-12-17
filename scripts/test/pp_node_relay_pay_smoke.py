#!/usr/bin/env python3
"""N-RELAY-PAY's relay side (pp_node_relay_pay_smoke.sh starts the ledger and passes it in the environment).

pp-node-plus with the relay role reads the local ledger network (node.relay.payment_network, _ledger, _genesis). The
owner O self-certifies the relay, registers, and sets an offer to friends at PRICE a month, paid to PAY_TO. A friend F
with O's invite: register answers payment_required; pay-quote answers a quote (amount = price, a reference); the
payer pays it with one ledger transfer whose meta is the reference; while it is not yet final the quote shows it seen
and F is admitted (it registers, ending by admitted_until); the relay credits F's paid time once the transfer is final; F registers with the invite, its registration ending no later than its paid time. /metrics and
`operator payments` say the same."""

import json
import os
import shutil
import signal
import subprocess
import sys
import time
import urllib.request

sys.path.insert(0, os.environ["PP_AMP_LAB_DIR"])
from labnode import LabNode  # noqa: E402

BIN_DIR = os.environ["PP_NODE_BIN_DIR"]
WORK = os.environ["WORK_DIR"]
LEDGER_CLIENT = os.environ["LEDGER_CLIENT"]
LEDGER_HOST = os.environ["LEDGER_HOST"]
NETWORK = os.environ["LEDGER_NETWORK"]
GENESIS = os.environ["LEDGER_GENESIS"]
PAYER_ID = os.environ["PAYER_ID"]
PAYER_KEY = os.environ["PAYER_KEY"]
PAY_TO = int(os.environ["PAY_TO"])

PRICE = 100
NODE_PORT = int(os.environ.get("PP_NODE_RELAY_PAY_UDP_PORT", "18741"))
STATUS_PORT = int(os.environ.get("PP_NODE_RELAY_PAY_STATUS_PORT", "18742"))
# The transfer is final the network's finality after its slot (pp_node_relay_pay_smoke.sh: an hour), then the watcher
# reads it within 20 s.
CREDIT_TIMEOUT_S = int(os.environ.get("PP_NODE_RELAY_PAY_CREDIT_TIMEOUT_SEC", str(
    int(os.environ.get("PP_NODE_RELAY_PAY_FINALITY_SEC", "3600")) + 600)))

failures = []


def expect(what, ok, detail=""):
    print(("✓ " if ok else "✗ ") + what + ("" if ok else f": {detail}"), flush=True)
    if not ok:
        failures.append(what)
    return ok


class Client(LabNode):
    def __init__(self, name, port):
        super().__init__(os.path.join(BIN_DIR, "pp-node-lab-client"), name,
                         ["--port", str(port), "--account-seed", f"{name:0<64}".encode().hex()[:64]],
                         log_path=os.path.join(WORK, f"{name}.log"))
        self.account = self.ready.get("account", "")

    def do(self, cmd, timeout=30, **fields):
        return self.command(cmd, timeout, cmd=cmd, **fields)


class Node:
    def __init__(self):
        self.data_dir = os.path.join(WORK, "node")
        self.log = open(os.path.join(WORK, "node.log"), "a")
        config = os.path.join(WORK, "node-config.json")
        with open(config, "w") as f:
            f.write("{}")  # never the developer's config
        self.binary, self.config = os.path.join(BIN_DIR, "pp-node-plus"), config
        self.args = [self.binary, "--config", config]
        self.env = {
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
            "HOME": WORK,
            "PP_PIN": "relay-pay-pin",
            "PP_NODE_DATA_DIR": self.data_dir,
            "PP_NODE_AMP_UDP_PORT": str(NODE_PORT),
            "PP_NODE_STATUS_ADDR": f"127.0.0.1:{STATUS_PORT}",
            "PP_NODE_ADVERTISE_MULTIADDRS": f"/ip4/127.0.0.1/udp/{NODE_PORT}/adp/2",
            "PP_NODE_MESH_PUBLISH": "0",
            "PP_NODE_RELAY_ENABLED": "1",
            "PP_NODE_RELAY_PAYMENT_NETWORK": NETWORK,
            "PP_NODE_RELAY_PAYMENT_LEDGER": LEDGER_HOST,
            "PP_NODE_RELAY_PAYMENT_GENESIS": GENESIS,
        }
        self.proc = None
        self.peer_id = None

    def operator(self, *args):
        return subprocess.run([self.binary, "operator", *args, "--config", self.config], env=self.env, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True, timeout=60)

    def start(self):
        self.proc = subprocess.Popen(self.args, env=self.env, stdin=subprocess.DEVNULL, stdout=self.log,
                                     stderr=subprocess.STDOUT)
        end = time.monotonic() + 30
        while time.monotonic() < end:
            if self.proc.poll() is not None:
                raise RuntimeError(f"pp-node-plus exited at start ({self.proc.returncode}): see {self.log.name}")
            try:
                if json.loads(self.http("/healthz")).get("ok"):
                    break
            except (OSError, ValueError):
                pass
            time.sleep(0.2)
        else:
            raise RuntimeError("pp-node-plus: /healthz did not answer within 30 s")
        status = json.loads(self.http("/status"))
        listen = status.get("listen_addrs") or [status.get("listen", "")]
        self.peer_id = listen[0].rsplit("/p2p/", 1)[-1] if listen and "/p2p/" in listen[0] else None
        if not self.peer_id:
            raise RuntimeError("pp-node-plus: no PeerId in /status")

    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.send_signal(signal.SIGTERM)
            try:
                self.proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait()

    def http(self, path):
        with urllib.request.urlopen(f"http://127.0.0.1:{STATUS_PORT}{path}", timeout=5) as r:
            return r.read().decode()

    def metric(self, name, **labels):
        want = ",".join(f'{k}="{v}"' for k, v in labels.items())
        for line in self.http("/metrics").splitlines():
            if line.startswith(name + ("{" + want + "}" if want else " ")):
                return float(line.rsplit(" ", 1)[1])
        return None


def ledger(*args):
    run = subprocess.run([LEDGER_CLIENT, *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                         timeout=60)
    if run.returncode != 0:
        raise RuntimeError(f"pp-client {' '.join(args)}: {run.stdout}")
    return run.stdout


def pay(reference, amount):
    """The payer's one transfer to PAY_TO, its meta the reference (PAYMENT.md § The payment request)."""
    op = os.path.join(WORK, "pay.json")
    ledger("-b", "--host", LEDGER_HOST, "op", "transfer", "--from", PAYER_ID, "--to", str(PAY_TO), "--amount",
           str(amount), "--meta", reference, "--fee", "10", "-o", op)
    ledger("op", "sign", op, "-k", PAYER_KEY)
    for attempt in range(3):
        try:
            ledger("-b", "--host", LEDGER_HOST, "op", "submit", op)
            return
        except RuntimeError:
            if attempt == 2:
                raise
            time.sleep(3)


def ms(value):
    """A time as the answer gives it: Unix ms, or an ISO 8601 text."""
    if isinstance(value, (int, float)):
        return int(value)
    if isinstance(value, str) and value:
        from datetime import datetime
        return int(datetime.fromisoformat(value.replace("Z", "+00:00")).timestamp() * 1000)
    return 0


def main():
    shutil.rmtree(WORK, ignore_errors=True)
    os.makedirs(WORK)
    node = Node()
    o = Client("o", NODE_PORT + 10)
    f = Client("f", NODE_PORT + 11)
    try:
        key = os.path.join(WORK, "operator.key")
        made = node.operator("self-certify", "--operator-key", key, "--owner", o.account)
        expect("the operator self-certifies the relay, owner O", made.returncode == 0, made.stdout)
        node.start()
        relay = node.peer_id
        for device in (o, f):
            device.do("endpoint", peer=relay, multiaddr=f"/ip4/127.0.0.1/udp/{NODE_PORT}/adp/2/p2p/{relay}")
        ident = o.do("relay_identity", node=relay)
        relay_id = ident.get("relay_id")
        if not expect("O reads the relay's identity, owner O", ident.get("ok") and ident.get("owner") == o.account,
                      ident):
            return
        f.do("relay_identity", node=relay)

        o.do("card", owned_relays=[relay_id])
        expect("O registers (the owner pays nothing)", o.do("relay_register", node=relay).get("ok"))
        offer = o.do("offer_set", node=relay, price=PRICE, network=NETWORK, pay_to=PAY_TO)
        expect(f"O sets an offer of {PRICE} a month, paid to {PAY_TO} on {NETWORK}", offer.get("ok"), offer)

        invite = o.do("invite", **{"for": f.account}).get("invite")
        refused = f.do("relay_register", node=relay, invite=invite)
        expect("F with O's invite: payment_required", refused.get("code") == "payment_required", refused)

        asked = f.do("pay_quote", node=relay, periods=1, invite=invite)
        quote = asked.get("quote") or {}
        reference = quote.get("reference", "")
        expect("F gets a quote: pending, the price, the offer's network and account, a reference",
               asked.get("ok") and quote.get("state") == "pending" and str(quote.get("amount")) == str(PRICE)
               and quote.get("network") == NETWORK and str(quote.get("pay_to")) == str(PAY_TO)
               and reference.startswith("pp-pay/1:"), asked)
        again = f.do("pay_quote", node=relay, periods=1, invite=invite).get("quote") or {}
        expect("asked again while pending: the same quote", again.get("reference") == reference, again)
        if not reference:
            return

        before = int(time.time() * 1000)
        pay(reference, PRICE)
        print(f"  paid {PRICE} with meta {reference}", flush=True)
        status = {}
        admitted = {}
        end = time.monotonic() + CREDIT_TIMEOUT_S
        while time.monotonic() < end:
            status = f.do("pay_quote", node=relay, periods=0, invite=invite).get("quote") or {}
            if status.get("state") == "credited":
                break
            if not admitted and ms(status.get("admitted_until")) > 0:
                admitted = status
                early = f.do("relay_register", node=relay, invite=invite)
                expect("seen before it is final, F is admitted: it registers, ending by admitted_until",
                       str(status.get("seen")) == str(PRICE) and early.get("ok")
                       and 0 < early.get("until", 0) <= ms(status.get("admitted_until")), [status, early])
            time.sleep(15)
        expect("F was admitted before the credit (the quote's seen and admitted_until)", bool(admitted), status)
        paid_until = ms(status.get("paid_until"))
        expect(f"the relay credits F once the transfer is final (within {CREDIT_TIMEOUT_S} s): about 30 days",
               status.get("state") == "credited" and paid_until >= before + 29 * 24 * 3600 * 1000, status)

        joined = f.do("relay_register", node=relay, invite=invite)
        expect("F registers with the invite, ending by its paid time",
               joined.get("ok") and 0 < joined.get("until", 0) <= paid_until, joined)
        expect("F renews its receipt", f.do("receipt_renew", node=relay).get("ok"))

        expect("/metrics: one credited quote", node.metric("pp_relay_pay_quotes", state="credited") == 1.0)
        expect(f"/metrics: {NETWORK} readable", node.metric("pp_relay_pay_network_available", network=NETWORK) == 1.0)
        expect("/metrics: the price in force", node.metric("pp_relay_offer_price_minor") == float(PRICE))
    finally:
        for device in (o, f):
            try:
                device.quit()
            except Exception:  # noqa: BLE001 - closing down
                pass
        node.stop()
    shown = node.operator("payments")
    expect("operator payments (the node stopped): F's paid time and the credited quote",
           shown.returncode == 0 and f.account in shown.stdout and reference in shown.stdout and "credited"
           in shown.stdout, shown.stdout)


if __name__ == "__main__":
    try:
        main()
    except Exception as e:  # noqa: BLE001 - reported as the finding
        failures.append(str(e))
        print(f"✗ {e}", flush=True)
    if failures:
        print(f"N-RELAY-PAY: {len(failures)} failure(s); logs in {WORK}", flush=True)
        sys.exit(1)
