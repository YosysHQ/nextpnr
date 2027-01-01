# SLG47910 counter

With Yosys on your PATH, run these commands from the nextpnr source directory after building
the SLG47910 backend.

```sh
build/nextpnr-himbaechel --device slg47910 --test
mkdir -p build/counter
(cd build/counter && ../../himbaechel/uarch/slg47910/examples/counter.sh ../nextpnr-himbaechel)
```

The script synthesizes [counter.v](counter.v), applies the pin constraints in
[counter.pcf](counter.pcf), and checks the placement and routing JSON files in `build/counter`.

In `placement.json`, LUTs store `init` and optional `init_lower` as hexadecimal strings
such as `"0x8000000000000001"`. Parse them as base 16 to preserve all 64 bits.

Each flip-flop's `d_source` names the wire type driving D. XQ accepts `LUTO`,
`CYO` or `XI`. OXQ accepts `FFQ`, `LUTLO` or `XI`. An empty string indicates
an unrouted input. The bitstream tools translate these names into mux settings.
