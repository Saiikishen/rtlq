# RTLQ Phase 2

RTLQ is a C++20 CLI for structural analysis of digital and mixed-signal designs.
It combines elaborated SystemVerilog, flat SPICE connectivity and explicit
one-bit analog/digital boundaries in an owned hardware graph. It answers
which pins, bits and registers are connected. Voltage, timing, polarity,
sampling thresholds, noise and circuit behavior require separate simulation.

## Run the example

From the extracted Windows package, use PowerShell and the Visual C++ 2022
x64 runtime. For a source build, use the executable in your build directory.
Compile one RTL revision at a time because both files define the same modules.

```powershell
.\out\rtlq.exe graph --top top rtl/base.sv --json
.\out\rtlq.exe trace --top top rtl/base.sv --direction reverse --target 'top.y[2]'
.\out\rtlq.exe trace --top top rtl/revised.sv --direction forward --target 'sig:top.b[6]'
.\out\rtlq.exe trace --top top rtl/base.sv --direction reverse --target 'top.q[2]' --through-state 1 --json
.\out\rtlq.exe trace --circuit examples/sensor.cir --top top rtl/base.sv --direction forward --target net:sensor
.\out\rtlq.exe trace --circuit examples/sensor.cir --top top rtl/revised.sv --direction reverse --target net:monitor --json
```

The original RTL is unchanged. The port binding on line 13 changes from
`b[7:4]` to `b[6:3]`. Both RTL graphs have 10 nodes and 9 interval edges.
With the same sensor circuit attached, both have 20 nodes and 21 edges.

| Query | Base | Revised |
|---|---|---|
| Inputs of `top.y[2]` | `top.b[6]`, `top.mask[2]` | `top.b[5]`, `top.mask[2]` |
| Fanout of `top.b[6]` | `top.y[2]`, stops at `top.q[2]` | `top.y[3]`, stops at `top.q[3]` |
| Fanout of `top.b[7]` | `top.y[3]`, stops at `top.q[3]` | Empty |
| Structural path from sensor to monitor | Present through bit 2 | Absent, the sensor reaches bit 3 |

The example uses a one-bit input bridge on `top.b[6]` and a one-bit output
bridge on `top.y[2]`. A structural path through the AND gate can exist even
when the mask would block the signal at runtime.

## Circuit input

Use `rtlq graph --circuit filter.cir --json` for an analog-only deck without
bridges. The first line is a SPICE title. Each subsequent line contains a
two-pin device, a full-line `*` comment, a bridge annotation or the required
`.end`. The parser accepts R, L, C and independent V/I sources with a static
value (optionally prefixed by DC). Positive passive values use decimal or
scientific notation with optional T, G, MEG, K, M, U, N, P or F suffixes.
Device values retain their input spelling. Subcircuits, transistor models,
includes, arbitrary directives and expressions are unsupported. The parser
does not execute netlist commands.

```spice
Sensor and monitor
V1 sensor 0 DC 1.8
R1 sensor sense 1k
C1 sense 0 100n
Rload monitor 0 10k
* rtlq: adc cmp1 sense top.b[6]
* rtlq: dac mon1 top.y[2] monitor
.end
```

ADC annotations connect an existing net to one top-level input bit. DAC
annotations connect one top-level output bit to an existing net. Each
creates a named bridge with two directed edges. These comments describe
the interface in RTLQ only. A SPICE simulator will ignore them. Duplicate
ADC drivers, invalid bits, reversed port directions, missing nets and
bridges to net 0 are errors.

## Graph and trace semantics

- `rtlq_core` has no Slang or JSON dependency. Build a `GraphSpec` with
  `elaborate` and/or `addCircuit`, then construct a `HardwareGraph`.
  The constructor validates endpoints and bit ranges, sorts the graph,
  removes duplicate edges and indexes both directions. A single graph
  supports repeated calls to `trace` after the compiler session ends.
- External IDs combine a namespace with a canonical path. Examples include
  `sig:top.u.d`, `dev:r1`, `net:sense` and `bridge:cmp1`. RTL names are
  hierarchical and case-sensitive. Circuit names are normalized to lowercase.
  Renaming a node or moving it to another hierarchy changes its ID.
  Source locations, parameters, insertion order and wiring do not enter IDs.
  A stable ID tracks a named object. Equivalence between revisions requires separate verification.
- A data edge maps `src_low + i` to `dst_low + i` for each lane below
  `width`. Control and clock edges broadcast one bit to the destination range.
  Device terminal edges store device-to-net pin incidence with `p` or `n`
  labels. They are traversed in both directions, independent of bias and
  frequency. Net 0 is a reference boundary, so unrelated grounded circuits
  do not become connected by the traversal.
- `--target` accepts typed IDs and plain RTL paths. Quote bit selectors in
  the shell. A whole bus returns one trace per bit up to 64 bits. Each breadth-first
  walk tracks node, lane and register depth. The 4,096-step limit per start bit
  bounds feedback and large fanout. A partial result identifies the cutoff.
- By default, reverse tracing stops at register outputs. Forward tracing
  reports prospective register writes as stops and can start at a register
  output. `--through-state N` allows N register crossings per path. A register
  may be reached both within budget and at the boundary via different paths.
  The trace describes possible data, enable and clock dependencies, without
  evaluating conditions, stored values or elapsed cycles.
- `graph` and `trace` emit schema `rtlq/phase2` with `--json`. Trace steps keep
  their original edge orientation in both directions. Each includes the typed
  endpoint IDs, bit labels, role, operation, source file and line, and the
  traversal depth before taking the step. `inputs` and `outputs` include
  top-level digital ports even when a bridge continues the trace.
  `electrical` lists reached devices, nets and bridges. An empty forward
  result is valid for an unused input. Detected unsupported consumers mark
  forward results partial across the design.
- SystemVerilog support covers simple unsigned descending zero-based vectors,
  named port connections, constant bit and range selects, concatenation,
  continuous assignments, equal-width bitwise AND and simple single-edge
  `always_ff` nonblocking full-register updates with an optional scalar
  enable. Use single drivers and simple hierarchy. Dynamic indexing, general
  arithmetic, asynchronous resets, complex procedural flow and aliases are
  outside the supported subset. Some unsupported constructs can escape
  detection. Use this tool for structural inspection only.

The original `rtlq inspect --top top --target 'top.y[2]' rtl/base.sv --json`
keeps the Phase 1 schema. It gets register and driver facts from slang-netlist
and uses the new graph for reverse tracing. The raw slang-netlist node and
edge counts describe a different representation.

| Exit | Meaning |
|---|---|
| 0 | Complete within the supported scope |
| 2 | Invalid CLI usage |
| 3 | Invalid circuit, compilation or graph construction |
| 4 | Unknown target or invalid bit selection |
| 6 | Partial analysis, check `unknown` or opaque nodes |
| 7 | Internal error |

## Build and test

Use a C++20 compiler, Ninja, CMake 3.28+ and Python 3.9+. On Windows use an
x64 developer shell for Visual Studio 2022 and a short build path. A first
full configure needs access to GitHub or the local dependency overrides below.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 4
ctest --test-dir build -C Release --output-on-failure
```

To build only the standalone graph library, circuit importer and C++ checks
without downloading dependencies, use CMake 3.25+.

```sh
cmake -S . -B build-core -DRTLQ_CORE_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-core --config Release
ctest --test-dir build-core -C Release --output-on-failure
```

To test a packaged binary directly from the project root, run the following.

```sh
python tests/check.py out/rtlq.exe
python tests/check_graph.py out/rtlq.exe
python tests/check_circuit.py out/rtlq.exe
```

The tests use hand-mapped values in `tests/golden.json` for reverse traces
and independently invert them to verify the fanout of all 48 input bus lanes
across both revisions. The executable never reads this reference file.

### Dependencies

`cmake/Dependencies.cmake` pins the GitHub revisions. It loads Slang v12.2 once and includes only the library subdirectory of slang-netlist v0.14.0 to avoid a second compiler build. The other inputs are fmt 12.2.0, MikePopoloski/regex boost-1.91.0, tomlplusplus 3.4.0 and nlohmann/json 3.12.0. For an offline configuration, supply extracted source directories for all six CMake cache variables below, then set `FETCHCONTENT_FULLY_DISCONNECTED=ON`.

| CMake override | Source directory |
|---|---|
| `FETCHCONTENT_SOURCE_DIR_SLANG` | MikePopoloski/slang |
| `FETCHCONTENT_SOURCE_DIR_SLANG_NETLIST` | jameshanlon/slang-netlist |
| `FETCHCONTENT_SOURCE_DIR_FMT` | fmtlib/fmt |
| `FETCHCONTENT_SOURCE_DIR_BOOST_REGEX` | MikePopoloski/regex |
| `FETCHCONTENT_SOURCE_DIR_TOMLPLUSPLUS` | marzer/tomlplusplus |
| `FETCHCONTENT_SOURCE_DIR_JSON` | nlohmann/json |
