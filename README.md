# RTLQ Phase 4

RTLQ combines SystemVerilog and hierarchical SPICE decks in a C++20 hardware
graph. Use `graph` and `trace` to inspect connectivity. Use `dc` to calculate
steady-state voltages and currents and evaluate one-bit ADC and DAC bridges
under explicit input and register values. Use `ac` for a frequency sweep
and `tran` for a step or pulse response. Both commands can emit a plot,
a table of samples or machine-readable JSON.

## Run a frequency sweep

These PowerShell commands use the standalone circuit executable from the
repository root. With a full build, substitute `.\build\rtlq.exe`.

```powershell
.\out\rtlq-analog.exe ac --circuit examples/rc.cir --source Vin --target net:out --start 1 --stop 1meg --points 601 --svg | Set-Content -Encoding utf8 rc.svg
.\out\rtlq-analog.exe ac --circuit examples/rlc.cir --source Vin --target net:out --start 1k --stop 10k --points 1001 --json
```

The first command plots the magnitude and phase of a 1 kΩ, 100 nF
low-pass filter. Its theoretical cutoff is 1,591.55 Hz. The sweep estimates
1,591.49 Hz. The second command measures a series RLC band-pass across
the load. Its sampled peak is near 5.04 kHz, with half-power frequencies
near 4.30 and 5.89 kHz.

- Choose an independent V or I source by name or device ID. The selected
  source has a unit phasor at zero phase. Other independent sources and
  ideal DACs have zero small-signal drive. ADCs draw no current. AC analyzes
  the linear electrical network with fixed digital drives. Use `tran` to see
  switching across a bridge.
- Give one `--target` net voltage or device current. `--start` and `--stop`
  are positive frequencies in Hz. The logarithmic sweep includes both
  endpoints and defaults to 101 points. Use `--points` for 2 to 10,001.
  SPICE suffixes apply to all dimensional values, including `m` for milli
  and `meg` for mega.
- The `rtlq/phase4` JSON response includes a `samples` array with
  `frequency_hz`, `real`, `imag`, `magnitude`, `db` and `phase_deg`. The
  response unit is the target unit divided by the source unit. The dB
  value is 20 log10 of the numerical magnitude in these units. Zero
  magnitude has undefined phase and dB, represented by JSON nulls, blank
  CSV fields and gaps in the plot.
- `peak_hz` identifies the largest sampled magnitude. The nearest
  `lower_half_power_hz` and `upper_half_power_hz` use interpolation in dB
  versus log frequency at 3.0103 dB below that peak. An unbracketed or
  undefined crossing is null. Widen the range or increase the point count
  if a narrow peak may have been missed.

## Simulate an analog step or mixed-signal pulse

```powershell
.\out\rtlq-analog.exe tran --circuit examples/rc.cir --source Vin --to 1.8 --step 1u --stop 500u --target net:out --target dev:r1 --csv | Set-Content -Encoding utf8 step.csv

foreach ($rev in 'base','revised') {
    .\out\rtlq.exe graph --top top "rtl/$rev.sv" --json |
        .\out\rtlq-analog.exe tran --rtl-graph - --circuit examples/sensor.cir --source V1 --to 0 --delay 50u --width 300u --step 1u --stop 700u --adc cmp1=900m --dac 'mon1=0,1.8' --set 'top.mask[2]=1' --set 'top.b[5]=0' --target net:sense --target bridge:cmp1 --target net:monitor --svg |
        Set-Content -Encoding utf8 "$rev.svg"
}
```

The pulse pulls the sensor source from 1.8 V to 0 V for 300 µs. The 100 µs
RC time constant delays the comparator response. At a 1 µs step the first
low sample is at 120 µs and the first subsequent high sample is at 415 µs.

| Revision | ADC on `top.b[6]` | DAC reading `top.y[2]` |
|---|---|---|
| Base | High, low, high | 1.8 V, 0 V, 1.8 V |
| Revised | High, low, high | 0 V throughout |

The revised binding routes bit 6 to lane 3. Lane 2 now reads bit 5, which
the command holds low. Change `--svg` to `--json` and remove the file
redirection to inspect `transitions` and the underlying samples.

### Time and waveform conventions

- `--to` is the **absolute** voltage or current after the step. The source
  begins at its DC value. `--delay` defaults to zero. With `--width` it
  returns to the initial value after one pulse. Times are seconds.
- The initial sample is the deck's DC operating point. Backward Euler
  uses the previous capacitor voltages and inductor currents. The time
  grid ends intervals at stimulus edges and at `--stop`, shortening
  `--step` as needed. The sample at a source edge is the pre-change
  value. The next interval uses the changed drive.
- The solver reevaluates ideal ADCs, combinational mappings and DACs at
  every sample. Each candidate drive starts from the same accepted history.
  Missing or ambiguous operating points fail the run. Register values stay
  fixed. This model omits propagation delay, hysteresis and clock scheduling.
  Decrease the step to check convergence, especially for oscillatory circuits.
  Backward Euler introduces numerical damping.
- Repeat `--target` for up to six net voltages, device currents or bridge
  bits. In JSON each entry of `waves` has a `target`, `unit` and `values`
  aligned with `time_s`. Each transition reports the bridge, RTL signal,
  new bit, index and adjacent sample times. These bound the observed
  change to the sampling interval. Intermediate changes may go undetected.
- For a step, `final_dc` uses a separate steady-state solve. The
  `settling_2pct_s` estimate measures from the source edge to the first
  sample that stays within 2% of the DC swing through the end of the run.
  At least two final samples must be in band. For the RC example this
  takes 394 µs. The estimate is null for pulses, bits, negligible swings,
  an unavailable final DC point or insufficient settling time.
- Use one output option. `--svg` produces a self-contained plot with
  half-power or transition markers. Closely spaced marker labels are
  suppressed. `--csv` streams a header and numeric samples. `--json`
  includes metadata and metrics. Default output is a human-readable table.
  Each format goes to stdout. New analysis errors use `AC_ERROR` or
  `TRAN_ERROR` with exit 5.
- A run is limited to 10,001 samples and 10,000 bridge transitions.
  Dense analysis also bounds estimated work by the number of solves,
  unknowns and graph size. Use fewer samples or a smaller circuit if a
  work limit is reached. A failed analysis emits no partial waveform.

## Try a mixed-signal operating point

The two 3 V resistor dividers in `examples/dual_sensor.cir` produce 2 V and
1 V at their taps. Each drives a comparator with a 1.5 V threshold. The DAC
reads output bit 2 and drives a 10 kΩ load. Run from the repository root.

```powershell
# Full build with Slang
.\build\rtlq.exe dc --circuit examples/divider.cir
.\build\rtlq.exe dc --top top rtl/base.sv --circuit examples/dual_sensor.cir --adc high=1.5 --adc low=1.5 --dac 'mon=0,1.8' --set 'top.mask[2]=1' --json
```

The standalone build reads the same digital graph from any Phase 2 or later
RTLQ frontend. To compare both designs in PowerShell using the two local executables,
run the following.

```powershell
foreach ($rev in 'base','revised') {
    .\out\rtlq.exe graph --top top "rtl/$rev.sv" --json |
        .\out\rtlq-analog.exe dc --rtl-graph - --circuit examples/dual_sensor.cir --adc high=1.5 --adc low=1.5 --dac 'mon=0,1.8' --set 'top.mask[2]=1'
}
```

| Design | Data selected for `top.y[2]` | Comparator result | Monitor voltage | Load current |
|---|---|---|---|---|
| `rtl/base.sv` | `top.b[6]` from `net:xhigh/tap` | 1 | 1.8 V | 180 µA |
| `rtl/revised.sv` | `top.b[5]` from `net:xlow/tap` | 0 | 0 V | 0 A |

Set `top.mask[2]=0` to drive both monitors low. To inspect why the readings
differ, replace `dc` and its stimulus options with
`trace --direction reverse --target net:monitor`, retaining the circuit and
RTL input. The changed input binding is on line 13 of each SystemVerilog file.

### DC model and CLI contract

- For analog-only decks, run `rtlq dc --circuit examples/divider.cir --json`.
  Voltages are relative to node 0. Positive current flows from the first
  device pin to the second. DAC current is positive from its net to ground,
  so a DAC supplying the load reports negative current.
- The core uses modified nodal analysis for linear resistors, independent DC
  voltage and current sources, open capacitors and shorted inductors. The
  dense solver supports 512 unknowns, counting non-reference net voltages
  and currents through voltage sources, inductors and DACs. It checks current
  balance and voltage constraints after solving. Floating nodes and conflicting
  ideal sources can make an operating point unsolvable.
- Repeat `--adc NAME=THRESHOLD` and `--dac NAME=LOW,HIGH` once per bridge.
  An ideal ADC draws no current and returns 1 when its computed voltage is
  at least the threshold. An ideal DAC imposes a voltage relative to node
  0, with LOW < HIGH. All levels are volts and accept SPICE suffixes.
- Use `--set 'top.mask[2]=1'` for each external input or stored register bit
  required by a DAC. Values are binary. Unused lanes need no stimulus. A
  fixed input cannot also be driven by an ADC. RTLQ follows bit mappings,
  concatenations, direct assignments and bitwise AND. All operands of an AND
  must be specified, even when one is zero. Registers retain the supplied
  value throughout the solve. The evaluator limits recursion to 256 levels
  and bounds the number of evaluated bits.
- For up to six DACs the engine tries each combination of low and high drives,
  solves the circuit, samples the ADCs and checks the resulting logic against
  the proposed drives. It returns only a unique consistent point. A solution
  says nothing about stability over time. Incomplete mixed-signal graphs,
  missing stimulus, logic loops, ambiguous feedback and failed DC solves
  yield diagnostics. Noise and transistor models are outside this release.
- With `--json`, `dc` emits one `rtlq/phase3` object. `volts` and `amps` map
  typed IDs to SI values. `logic` holds fixed bits, ADC outputs and evaluated
  lanes as booleans. The `adc` and `dac` arrays identify each net, RTL bit,
  conversion setting and result. An error object has `code` and `message`
  and omits the numerical result.
- `graph`, `trace`, `dc`, `ac` and `tran` accept either SystemVerilog sources with `--top`
  in the full build or `--rtl-graph FILE.json` in either build. Use `-` for
  standard input. Export a digital-only `graph --json` before attaching a
  circuit. A snapshot represents its export time. Regenerate it after RTL
  changes. The loader validates the graph format without consulting source files.

## Structural examples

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

Use `rtlq graph --circuit examples/divider.cir --json` for an analog-only deck
without bridges. The first line is a SPICE title and the deck ends with
`.end`. The parser accepts full-line `*` comments, subcircuits, R, L, C
and independent V/I sources with a static
value (optionally prefixed by DC). Positive passive values use decimal or
scientific notation with optional T, G, MEG, K, M, U, N, P or F suffixes.
M means milli and MEG means mega. Device values retain their resolved
spelling. Transistor models, file includes, arbitrary directives and
arithmetic expressions are unsupported. The parser never executes commands.

```spice
Example with one instance and two named parameters
V1 supply 0 3
.subckt divider pos neg params: upper=1k lower=2k
Rtop pos tap {upper}
Rbottom tap neg {lower}
.ends divider
Xlow supply 0 divider upper=2k lower=1k
.end
```

Instances bind positional pins. An X instance may refer to a definition
later in the deck. Parameters have literal defaults. Use `{name}` as an
entire device value or as an override passed to a child. Device IDs such as
`dev:xlow/rtop` and private nets such as `net:xlow/tap` include the instance
path. Pins resolve to the caller's nets and 0 is the only global reference.
Bridge annotations belong at the top level and can name internal nets with
the slash path. Device source lines refer to their definition. Recursive
calls, nested definitions, more than 32 instance levels or expansions above
100,000 combined devices and instance calls are rejected.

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
  detection. Use the DC and transient evaluators only with the documented RTL subset.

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
| 5 | Analysis failed, missing stimulus, work limit or no unique solvable point |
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

For an offline circuit CLI, use CMake 3.25+ and a local nlohmann/json 3.12
include directory containing `nlohmann/json.hpp`. The optional
`RTLQ_TEST_FRONTEND` path enables testing both SystemVerilog revisions through
an existing RTLQ executable. This configuration builds `rtlq-analog` and
supports `graph`, `trace`, `dc`, `ac` and `tran` with circuits or digital graph snapshots.

```sh
cmake -S . -B build-analog -G Ninja -DCMAKE_BUILD_TYPE=Release -DRTLQ_ANALOG_ONLY=ON -DRTLQ_JSON_INCLUDE_DIR=/path/to/single_include -DRTLQ_TEST_FRONTEND=/path/to/rtlq
cmake --build build-analog --parallel 4
ctest --test-dir build-analog -C Release --output-on-failure
```

To build only the standalone graph library, circuit importer, solvers and C++ checks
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
python tests/check_hierarchy.py out/rtlq-analog.exe
python tests/check_dc.py out/rtlq-analog.exe out/rtlq.exe
python tests/check_waves.py out/rtlq-analog.exe out/rtlq.exe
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
