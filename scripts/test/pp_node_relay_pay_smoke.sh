#!/usr/bin/env bash
# N-RELAY-PAY (projects/relay-payment): a friend pays a relay on a ledger, on real processes and sockets.
#
# A local pp-ledger network on a fresh genesis (pp-ledger's own smoke library: a beacon, a relay, a miner; two funded
# accounts, alice and bob), then pp-node-plus with the relay role, reading that network, and two devices
# (pp-node-lab-client): the owner O and a friend F. pp_node_relay_pay_smoke.py runs the relay's side:
#   O self-certifies the relay, registers, sets a priced offer paid to alice; F with O's invite is refused
#   (payment_required), asks for a quote, bob pays it on the ledger with the reference as the transfer's meta, the
#   relay credits F's paid time, and F registers with the invite, its registration ending by its paid time.
#
# A run lasts a little over an hour: the relay counts only final transfers, and a ledger's finality is an hour at
# least (PP_NODE_RELAY_PAY_FINALITY_SEC, default 3600).
#
# This needs a pp-ledger checkout with its apps built at pp-node's pp-ledger pin (pp-beacon, pp-relay, pp-miner,
# pp-client):
#   PP_LEDGER_ROOT       pp-ledger checkout (default: ../pp-ledger beside this repo)
#   PP_LEDGER_BUILD_DIR  its build directory (default: $PP_LEDGER_ROOT/build)
#   PP_LOCAL_BUILD_DIR   this repo's build with pp-node-plus and the lab client (-DPP_NODE_BUILD_LAB=ON;
#                        default: ./build)
#
# Usage:
#   ./scripts/test/pp_node_relay_pay_smoke.sh
set -euo pipefail

PB_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
PP_LEDGER_ROOT="${PP_LEDGER_ROOT:-${PB_ROOT}/../pp-ledger}"
LOCAL_BUILD="${PP_LOCAL_BUILD_DIR:-${PB_ROOT}/build}"
NODE_BIN_DIR="${LOCAL_BUILD}/src/app/node"
AMP_LAB_DIR="${LOCAL_BUILD}/_deps/pp_cpp_amp-src/tools/lab"

[[ -f "${PP_LEDGER_ROOT}/scripts/test/pp_ledger_smoke_lib.sh" ]] ||
  { echo "pp-ledger checkout not found at ${PP_LEDGER_ROOT} (set PP_LEDGER_ROOT)" >&2; exit 1; }
for bin in pp-node-plus pp-node-lab-client; do
  [[ -x "${NODE_BIN_DIR}/${bin}" ]] ||
    { echo "${bin} not found in ${NODE_BIN_DIR} (set PP_LOCAL_BUILD_DIR; the lab client needs -DPP_NODE_BUILD_LAB=ON)" >&2; exit 1; }
done
[[ -f "${AMP_LAB_DIR}/labnode.py" ]] || { echo "pp-cpp-amp's labnode.py not found in ${AMP_LAB_DIR}" >&2; exit 1; }

export PP_LEDGER_SMOKE_MINERS=1
export PP_LEDGER_BUILD_DIR="${PP_LEDGER_BUILD_DIR:-${PP_LEDGER_ROOT}/build}"
export PP_LEDGER_SMOKE_DIR="${PP_LEDGER_SMOKE_DIR:-${PP_LEDGER_BUILD_DIR}/test-relay-pay}"
# The relay counts only final transfers, and a block is final its network's finalitySeconds after its slot: a day by
# default, an hour at least (pp-ledger's ConfigPolicy). The smoke's network takes the hour, so a run lasts a little
# over an hour. The library's fixtures, with that one field added.
FINALITY_SECONDS="${PP_NODE_RELAY_PAY_FINALITY_SEC:-3600}"
fixtures="$(mktemp -d)"
cp -r "${PP_LEDGER_ROOT}/scripts/test/fixtures/." "$fixtures/"
python3 - "$fixtures/init-config.json.tmpl" "$FINALITY_SECONDS" <<'PY'
import sys
path, seconds = sys.argv[1], sys.argv[2]
text = open(path).read()
open(path, "w").write(text.replace('"networkId": "__NETWORK_ID__",',
                                   f'"networkId": "__NETWORK_ID__",\n  "finalitySeconds": {seconds},', 1))
PY
grep -q '"finalitySeconds"' "$fixtures/init-config.json.tmpl" || { echo "could not set finalitySeconds" >&2; exit 1; }
export PP_LEDGER_SMOKE_FIXTURES="$fixtures"
# shellcheck source=/dev/null
source "${PP_LEDGER_ROOT}/scripts/test/pp_ledger_smoke_lib.sh"

verify_build
trap 'stop_network || true; rm -rf "$fixtures"' EXIT
stop_network || true
rm -rf "$TEST_DIR"
network_up
inject_transactions_for_block_production
wait_for_account $((1 << 30)) '"mBalances"' "alice was not created"
wait_for_account $(((1 << 30) + 1)) '"mBalances"' "bob was not created"

ledger="$(relay_multiaddr)"
# The genesis hash is block 0's hash (pp-ledger NETWORK_CARD.md), as the settings pin it.
block0="$(run_pp_client -b --host "$ledger" block 0)" || die "pp-client block 0 failed"
genesis="$(grep -oE '"hash" *: *"(0x)?[0-9a-fA-F]{64}"' <<<"$block0" | head -1 | grep -oE '[0-9a-fA-F]{64}' |
  tr 'A-F' 'a-f')"
[[ -n "$genesis" ]] || die "no hash in block 0: ${block0}"
echo -e "${GREEN}✓ Ledger network ${SMOKE_NETWORK_ID}, genesis ${genesis}, read at ${ledger}${NC}"

PP_NODE_BIN_DIR="$NODE_BIN_DIR" PP_AMP_LAB_DIR="$AMP_LAB_DIR" \
  LEDGER_CLIENT="${BUILD_DIR}/app/pp-client" LEDGER_HOST="$ledger" LEDGER_NETWORK="$SMOKE_NETWORK_ID" \
  LEDGER_GENESIS="$genesis" PAYER_ID=$(((1 << 30) + 1)) PAYER_KEY="${TEST_DIR}/keys/bob.key" \
  PAY_TO=$((1 << 30)) WORK_DIR="${TEST_DIR}/relay-pay" \
  python3 "${PB_ROOT}/scripts/test/pp_node_relay_pay_smoke.py"
echo -e "${GREEN}N-RELAY-PAY PASSED${NC}"
