# rtlq · Phase 1

A C++20, read-only SystemVerilog inspection CLI. It elaborates a selected top with Slang, builds a slang-netlist dependency graph, and reports instance ports, register events and the immediate driver ranges annotated by the graph. A small independent pass over bound Slang expressions explains specific combinational bit connections in the supported subset.

## Try the two designs

Use the included x64 Windows executable from the extracted project directory. The Microsoft Visual C++ 2022 x64 runtime must be available. Each invocation compiles one revision. Both files define the same modules, so passing them together gives a duplicate definition.

```powershell
.\out\rtlq.exe inspect --top top --target 'top.y[2]' rtl/base.sv
.\out\rtlq.exe inspect --top top --target 'top.y[2]' rtl/revised.sv --json
.\out\rtlq.exe inspect --top top --target top.u.d rtl/base.sv
.\out\rtlq.exe inspect --top top --target 'top.q[2]' rtl/base.sv
```

To run all six integration checks directly against that binary, with Python 3.9 or later, run `python tests/check.py out/rtlq.exe`. No Python packages are required.

| Query | Expected observation |
|---|---|
| `top.y[2]` | Base reaches `top.b[6]` and `top.mask[2]`. Revised reaches `top.b[5]` and `top.mask[2]`. |
| `top.y` | The low four data lanes change. The high four and all mask lanes remain connected to the same inputs. |
| `top.u.d` | The elaborated formal input is split into two drive ranges, 0–3 and 4–7. |
| `top.q[2]` | The trace stops at state. The register report shows a positive edge on `top.clk`. |

The concatenation changes on line 13. The AND expression on line 5 remains the same. Both graphs contain 16 nodes and 16 edges, so counts alone cannot distinguish the revisions. The reference values in `tests/golden.json` came from the earlier hand-mapped model. The C++ program reads the requested RTL every time and never reads that JSON. The comparison runs in the test harness. There is no `diff` command in this phase.

## Build from source

Use stock CMake 3.28 or later, Ninja, Python 3.9+ (3.11 recommended), and a C++20 compiler. Use an x64 developer shell for Visual Studio 2022 on Windows. GCC 13+ or Clang 17+ are suggested for Linux. Downloading the pinned GitHub archives takes network access on first configure. Keep the build directory short on Windows. Lower the parallel job count if RAM is limited.

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target rtlq --parallel 4
ctest --test-dir build -C Release --output-on-failure
```

Run `build/rtlq inspect --top top --target 'top.y' rtl/base.sv --json` from the project root after building. Pass multiple files in source order for a design split into several files.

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

## How it works

1. The CLI accepts `inspect --top MODULE [--target PATH] [--json] FILE.sv ...`. Omit the target to return hierarchy and register information. Quote bracketed targets in the shell.
2. The frontend driver checks diagnostics, elaborates the design and visits the instance tree. Before freezing the compilation, the adapter copies the hierarchy and builds a small table of aligned source and destination intervals for the supported connections.
3. Slang analysis runs before `NetlistGraph::build`. The `netlist`, `registers` and `netlist_drivers` fields use slang-netlist directly. Its driver list covers annotated edges. It can contain both the storage declaration and an assignment site.
4. The `traces` field follows the separately derived interval table upstream. Each step records the operation and source location. The walk stops at registers, primary inputs or unmodeled expressions. When tracing individual bits, a lane offset is translated at each binding.
5. The frontend returns owned C++ records. Output serialization happens after the compiler session ends. In JSON mode, stdout contains one object under schema `rtlq/phase1`. Driver diagnostics go to stderr.

| Exit | Meaning |
|---|---|
| 0 | Complete inspection in the phase 1 scope |
| 2 | Invalid CLI usage |
| 3 | Input, compilation or elaboration error |
| 4 | Unknown target, invalid bit or an unbounded whole-bus request |
| 6 | A trace reached unsupported logic or its visit limit. See `unknown`. |
| 7 | Unexpected exception |

## Limits and validation

The trace experiment supports simple unsigned, zero-based descending packed vectors, direct named port bindings, static literal part-selects, concatenations, plain continuous assignments and equal-width bitwise AND. Use simple module hierarchies with single drivers. Request one bit for buses wider than 64 bits. Each bit walk has a 4,096-state limit. The register summary is separate from the data trace. Timing, clock-domain safety, aliases, inouts, complex procedural logic, multiple drivers, general expression dependencies and equivalence are outside this scope. The guard for unsupported constructs is incomplete for arbitrary SystemVerilog designs. Use the tool for inspection only.

The Windows build was compiled and tested with MSVC 19.44, Ninja 1.10.2, Python 3.11 and local dependency sources verified against their pinned Git blobs. The local shell had no GitHub DNS access and its newest CMake was 3.25. To run the tests, the temporary Slang checkout used a lowered CMake version check and omitted the newer FetchContent exclude option. No upstream C++ files were changed. The normal online fetch path with stock CMake 3.28+ and other operating systems were not tested here. See `out/reports` in the packaged build for captured JSON and test results.
