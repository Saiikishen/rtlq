"""Phase 2 CLI checks using the hand-mapped dependencies of both RTL revisions."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
GOLDEN = json.loads((ROOT / "tests/golden.json").read_text(encoding="utf-8"))
DESIGNS = {"rtl/base.sv": "before", "rtl/revised.sv": "after"}


class HardwareGraph(unittest.TestCase):
    def cli(self, *args, expect=0):
        cmd = [str(EXE), *args, "--json"]
        result = subprocess.run(cmd, cwd=ROOT, capture_output=True, timeout=15,
                                encoding="utf-8")
        self.assertEqual(result.returncode, expect, (cmd, result.stdout, result.stderr))
        doc = json.loads(result.stdout)
        self.assertEqual(doc["schema"], "rtlq/phase2")
        self.assertEqual(doc["status"], {0: "ok", 6: "partial"}.get(expect, "error"))
        return doc

    def graph(self, file):
        return self.cli("graph", "--top", "top", str(file))

    def trace(self, file, direction, target, *extra, expect=0):
        return self.cli("trace", "--top", "top", "--direction", direction,
                        "--target", target, *extra, str(file), expect=expect)

    def test_graph_identity(self):
        baseline = self.graph("rtl/base.sv")
        self.assertEqual(baseline, self.graph("rtl/base.sv"))
        with tempfile.TemporaryDirectory(prefix="rtlq graph ") as directory:
            moved = Path(directory) / "moved circuit.sv"
            source = (ROOT / "rtl/base.sv").read_text(encoding="utf-8")
            moved.write_text("// Source lines moved.\n\n" + source, encoding="utf-8")
            def identities(graph):
                return {node["path"]: node["id"] for node in graph["nodes"]}
            self.assertEqual(identities(baseline), identities(self.graph(moved)))
        expected = {"top." + name for name in
                    ("a", "b", "mask", "q", "clk", "en", "y", "u.d", "u.mask", "u.y")}
        for file in DESIGNS:
            with self.subTest(file=file):
                graph = self.graph(file)
                ids = {node["id"] for node in graph["nodes"]}
                self.assertEqual(len(ids), len(graph["nodes"]))
                self.assertEqual(ids, {"sig:" + path for path in expected})
                for node in graph["nodes"]:
                    self.assertEqual(node["id"], "sig:" + node["path"])
                    scalar = node["path"] in ("top.clk", "top.en")
                    self.assertEqual(node["width"], 1 if scalar else 8)
                for edge in graph["edges"]:
                    self.assertIn(edge["from"], ids)
                    self.assertIn(edge["to"], ids)
                    self.assertGreater(edge["width"], 0)
                ranges = [(e["src_low"], e["dst_low"], e["width"])
                          for e in graph["edges"] if e["from"] == "sig:top.b"
                          and e["to"] == "sig:top.u.d"]
                self.assertEqual(ranges, [(4 if file == "rtl/base.sv" else 3, 0, 4)])

    def test_reverse(self):
        for file, side in DESIGNS.items():
            with self.subTest(file=file):
                traces = self.trace(file, "reverse", "top.y")["traces"]
                self.assertEqual([r["target"] for r in traces], [g["target"] for g in GOLDEN])
                for row, golden in zip(traces, GOLDEN):
                    self.assertCountEqual(row["inputs"], golden[side])
                    self.assertEqual(row["state_stops"], [])
                    self.assertEqual(row["unknown"], [])
                    for step in row["steps"]:
                        self.assertEqual(step["role"], "data")
                        self.assertEqual(Path(step["site"]["file"]).name, Path(file).name)
                        self.assertEqual(step["site"]["line"], 5 if step["op"] == "and" else 13)
                self.assertEqual(self.trace(file, "reverse", "sig:top.y[2]")["traces"],
                                 [traces[2]])
                steps = {(s["from"], s["to"]) for s in traces[2]["steps"]}
                self.assertIn((golden_input(side), "top.u.d[2]"), steps)
                self.assertIn(("top.u.d[2]", "top.u.y[2]"), steps)
                self.assertIn(("top.u.y[2]", "top.y[2]"), steps)

    def test_forward_inverse(self):
        # Invert the independent manual fixture. Include unused bits in each bus.
        for file, side in DESIGNS.items():
            for name in ("a", "b", "mask"):
                with self.subTest(file=file, bus=name):
                    rows = self.trace(file, "forward", "sig:top." + name)["traces"]
                    self.assertEqual(len(rows), 8)
                    for bit, row in enumerate(rows):
                        source = f"top.{name}[{bit}]"
                        self.assertEqual(row["target"], source)
                        expected = [g["target"] for g in GOLDEN if source in g[side]]
                        self.assertCountEqual(row["outputs"], expected)
                        self.assertCountEqual(row["state_stops"],
                                              [s.replace(".y[", ".q[") for s in expected])
                        self.assertEqual(row["unknown"], [])
                        if not expected:
                            self.assertEqual(row["steps"], [])

    def test_state_and_broadcast(self):
        for file, side in DESIGNS.items():
            with self.subTest(file=file):
                stop, = self.trace(file, "reverse", "top.q[2]")["traces"]
                self.assertEqual(stop["state_stops"], ["top.q[2]"])
                self.assertEqual(stop["inputs"], [])
                args = ("--through-state", "1")
                row, = self.trace(file, "reverse", "top.q[2]", *args)["traces"]
                self.assertCountEqual(row["inputs"], GOLDEN[2][side] + ["top.en[0]", "top.clk[0]"])
                self.assertEqual(row["state_stops"], [])
                self.assertEqual({s["from"]: s["role"] for s in row["steps"]
                                  if s["to"] == "top.q[2]"},
                                 {"top.y[2]": "data", "top.en[0]": "control", "top.clk[0]": "clock"})
                for scalar in ("top.en", "top.clk"):
                    row, = self.trace(file, "forward", scalar, *args)["traces"]
                    self.assertCountEqual(row["outputs"], [f"top.q[{bit}]" for bit in range(8)])
                row, = self.trace(file, "forward", golden_input(side), *args)["traces"]
                self.assertCountEqual(row["outputs"], ["top.y[2]", "top.q[2]"])

    def test_bit_select_and_register_chain(self):
        with tempfile.TemporaryDirectory() as directory:
            sv = Path(directory) / "bit.sv"
            sv.write_text("module top(input logic [7:0] d, input logic clk, output logic q);\n"
                          "logic r; always_ff @(negedge clk) begin r <= d[4]; q <= r; end\n"
                          "endmodule\n", encoding="utf-8")
            row, = self.trace(sv, "reverse", "top.q", "--through-state", "1")["traces"]
            self.assertEqual(row["state_stops"], ["top.r[0]"])
            row, = self.trace(sv, "reverse", "top.q", "--through-state", "2")["traces"]
            self.assertEqual(row["inputs"], ["top.clk[0]", "top.d[4]"])
            self.assertEqual([s["op"] for s in row["steps"] if s["role"] == "clock"],
                             ["negedge", "negedge"])
            rows = self.trace(sv, "forward", "top.d", "--through-state", "2")["traces"]
            self.assertEqual([r["target"] for r in rows if r["outputs"]], ["top.d[4]"])

    def test_errors_and_unsupported(self):
        for bad in ("top.missing", "sig:top.y[8]", "top.y[-1]", "top.y[abc]"):
            result = self.trace("rtl/base.sv", "reverse", bad, expect=4)
            self.assertEqual(result["code"], "TARGET_ERROR")
        bad_direction = self.trace("rtl/base.sv", "sideways", "top.a", expect=2)
        self.assertEqual(bad_direction["code"], "USAGE")
        with tempfile.TemporaryDirectory() as directory:
            sv = Path(directory) / "arithmetic.sv"
            sv.write_text("module top(input logic [3:0] m, n, output logic [3:0] y);\n"
                          "assign y = m + n;\nendmodule\n", encoding="utf-8")
            row, = self.trace(sv, "reverse", "top.y[2]", expect=6)["traces"]
            self.assertEqual(row["inputs"], [])
            self.assertTrue(row["unknown"])
            self.trace(sv, "forward", "top.m[2]", expect=6)
            sv.write_text("module top(input wire a, output wire y); buf b(y,a); endmodule\n",
                          encoding="utf-8")
            self.trace(sv, "forward", "top.a", expect=6)


def golden_input(side):
    return next(label for label in GOLDEN[2][side] if label.startswith("top.b["))


if __name__ == "__main__":
    EXE = Path(sys.argv.pop(1)).resolve()
    unittest.main(verbosity=2)
