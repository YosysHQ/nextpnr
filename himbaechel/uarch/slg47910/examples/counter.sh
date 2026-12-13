#!/usr/bin/env bash

# Run in a scratch directory with the nextpnr executable as the first argument.
set -euo pipefail
example=$(cd "$(dirname "$0")" && pwd)
nextpnr=${1:-nextpnr-himbaechel}

yosys -q -p 'synth_xilinx -top top -noiopad -noclkbuf -flatten; write_json counter.json' \
    "$example/counter.v"
"$nextpnr" --device slg47910 --json counter.json -o pins="$example/counter.pcf" \
    -o placement=placement.json -o routing=routing.json

python3 - <<'PY'
import json
import re

with open("placement.json") as f:
    placement = json.load(f)
with open("routing.json") as f:
    routing = json.load(f)
assert placement["ffs"] and placement["luts"], "Expected a placed counter"
sources = {"XQ": {"XI", "LUTO", "CYO"}, "OXQ": {"XI", "FFQ", "LUTLO"}}
for ff in placement["ffs"]:
    assert ff["d_source"] in sources[ff["slot"]]
for lut in placement["luts"]:
    assert re.fullmatch(r"0x[0-9a-f]{16}", lut["init"])
    has_lower_lut = "lower" in lut
    if has_lower_lut:
        assert re.fullmatch(r"0x[0-9a-f]{16}", lut["init_lower"])
assert any(net["pips"] for net in routing["nets"]), "Expected routed nets"
PY
