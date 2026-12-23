"""End-to-end checks against a real executable, never an in-process mock."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

EXE = Path(sys.argv[1]).resolve()
ROOT = Path(__file__).resolve().parents[1]
GOLDEN = json.loads((ROOT / "tests/golden.json").read_text(encoding="utf-8"))


class Inspect(unittest.TestCase):
    def run_cli(self, *args, expect=0):
        p = subprocess.run([str(EXE), *args], cwd=ROOT, text=True, encoding="utf-8",
                           capture_output=True, timeout=15)
        self.assertEqual(p.returncode, expect, (args, p.stdout, p.stderr))
        result = json.loads(p.stdout)
        self.assertEqual(result["schema"], "rtlq/phase1")
        self.assertEqual(result["status"], {0: "ok", 6: "partial"}.get(expect, "error"))
        return result

    def inspect(self, file, target="top.y", expect=0):
        return self.run_cli("inspect", "--top", "top", "--target", target,
                            "--json", str(file), expect=expect)

    def check_design(self, file, side):
        report = self.inspect(file)
        self.assertEqual(report["top"], "top")
        self.assertGreater(report["netlist"]["nodes"], 0)
        self.assertGreater(report["netlist"]["edges"], 0)
        hierarchy = {i["path"]: i for i in report["instances"]}
        self.assertEqual(set(hierarchy), {"top", "top.u"})
        self.assertEqual(hierarchy["top.u"]["module"], "lane")
        self.assertEqual({p["name"]: (p["width"], p["direction"])
                          for p in hierarchy["top.u"]["ports"]},
                         {"d": (8, "input"), "mask": (8, "input"), "y": (8, "output")})
        self.assertEqual([d["path"] for d in report["netlist_drivers"]], ["top.u.y"])
        self.assertEqual(len(report["traces"]), 8)
        for row, expected in zip(report["traces"], GOLDEN):
            self.assertEqual(row["target"], expected["target"])
            self.assertEqual(row["inputs"], expected[side])
            self.assertEqual(row["unknown"], [])
            self.assertEqual(row["state_stops"], [])
            self.assertEqual({s["op"] for s in row["steps"]},
                             {"and", "input_binding", "output_binding"})
            for step in row["steps"]:
                self.assertEqual(Path(step["site"]["file"]).name, Path(file).name)
                self.assertEqual(step["site"]["line"], 5 if step["op"] == "and" else 13)
        # A split formal has two driver ranges, not just the first name match.
        child = self.inspect(file, "top.u.d")
        self.assertEqual([(d["low"], d["high"]) for d in child["netlist_drivers"]],
                         [(0, 3), (4, 7)])
        self.assertEqual(self.inspect(file, "top.y[2]")["traces"], [report["traces"][2]])

    def base(self):
        self.check_design("rtl/base.sv", "before")

    def revised(self):
        self.check_design("rtl/revised.sv", "after")

    def compare(self):
        old = self.inspect("rtl/base.sv")["traces"]
        new = self.inspect("rtl/revised.sv")["traces"]
        self.assertEqual(len(old), len(new))
        self.assertEqual(len(old), 8)
        changed = []
        for i, (a, b) in enumerate(zip(old, new)):
            src, dst = set(a["inputs"]), set(b["inputs"])
            if src != dst:
                changed.append(i)
            self.assertEqual(sorted(src - dst), GOLDEN[i]["removed"])
            self.assertEqual(sorted(dst - src), GOLDEN[i]["added"])
        self.assertEqual(changed, [0, 1, 2, 3])

    def state(self):
        for file in ("rtl/base.sv", "rtl/revised.sv"):
            report = self.inspect(file, "top.q[2]")
            self.assertEqual(len(report["registers"]), 1)
            reg = report["registers"][0]
            self.assertEqual(reg["path"], "top.q")
            self.assertEqual(reg["events"], ["PosEdge top.clk"])
            self.assertEqual(report["traces"][0]["state_stops"], ["top.q[2]"])
            self.assertEqual(report["traces"][0]["inputs"], [])
            self.assertIn(15, [d["site"]["line"] for d in report["netlist_drivers"]
                               if d["kind"] == "assignment"])
            self.assertEqual([d["kind"] for d in report["netlist_drivers"]],
                             ["assignment", "register"])
            self.assertEqual(self.inspect(file, "top.q[2]"), report)

    def controls(self):
        # Independent design and file path. A whole-vector operation with
        # carry must not be represented as a lane-preserving AND.
        with tempfile.TemporaryDirectory(prefix="rtlq test ") as directory:
            sv = Path(directory) / "other circuit.sv"
            def circuit(expr):
                sv.write_text("module top(input logic [3:0] m, n, output logic [3:0] y);\n"
                              f"assign y = {expr};\nendmodule\n", encoding="utf-8")
            circuit("{n[1:0], m[3:2]}")
            self.assertEqual(self.inspect(sv, "top.y[1]")["traces"][0]["inputs"], ["top.m[3]"])
            circuit("m + n")
            part = self.inspect(sv, "top.y[1]", expect=6)
            self.assertEqual(part["traces"][0]["unknown"], ["top.y[1]"])
            self.assertEqual(part["traces"][0]["inputs"], [])

    def diagnostics(self):
        self.assertEqual(self.run_cli("inspect", "--json", expect=2)["code"], "USAGE")
        self.assertEqual(self.run_cli("inspect", "--top", "missing", "--json",
                                      "rtl/base.sv", expect=3)["code"], "BUILD_ERROR")
        for bad in ["top.missing", "top.y[99]", "top.y[foo]", "top.y[-1]"]:
            self.assertEqual(self.inspect("rtl/base.sv", bad, expect=4)["code"], "TARGET_ERROR")
        with tempfile.TemporaryDirectory() as directory:
            sv = Path(directory) / "invalid.sv"
            sv.write_text("module top( ; endmodule\n", encoding="utf-8")
            self.assertEqual(self.inspect(sv, expect=3)["code"], "BUILD_ERROR")


if __name__ == "__main__":
    cases = sys.argv[2:] or ["base", "revised", "compare", "state", "controls", "diagnostics"]
    result = unittest.TextTestRunner(verbosity=2).run(unittest.TestSuite(Inspect(c) for c in cases))
    sys.exit(0 if result.wasSuccessful() else 1)
