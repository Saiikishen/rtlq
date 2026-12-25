"""Black-box tests for electrical topology and explicit mixed-signal boundaries."""
from pathlib import Path
import json
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXAMPLE = "examples/sensor.cir"


class Circuit(unittest.TestCase):
    def cli(self, *args, expect=0):
        cmd = [str(EXE), *args, "--json"]
        run = subprocess.run(cmd, cwd=ROOT, capture_output=True, timeout=15, encoding="utf-8")
        self.assertEqual(run.returncode, expect, (cmd, run.stdout, run.stderr))
        doc = json.loads(run.stdout)
        self.assertEqual(doc["schema"], "rtlq/phase2")
        self.assertEqual(doc["status"], "ok" if expect == 0 else "error")
        return doc

    def trace(self, deck, direction, target, *args):
        doc = self.cli("trace", "--circuit", str(deck), "--direction", direction,
                       "--target", target, *args)
        self.assertEqual(doc["analysis"], "structural")
        row, = doc["traces"]
        return row

    def test_passive_network(self):
        with tempfile.TemporaryDirectory() as temp:
            deck = Path(temp) / "passive.cir"
            deck.write_text("RLC network\nVref In 0 DC 1.8\nR1 in A 1k\n"
                            "C1 a 0 2.2n\nL1 A OUT 3u\nIload out 0 -1e-4\n"
                            "R2 isolated 0 10MEG\n.end\n", encoding="utf-8")
            doc = self.cli("graph", "--circuit", str(deck))
            nodes = {n["id"]: n for n in doc["nodes"]}
            self.assertEqual(nodes["dev:c1"]["value"], "2.2n")
            self.assertEqual(nodes["dev:r1"]["model"], "R")
            self.assertEqual(nodes["net:0"]["kind"], "reference")
            self.assertEqual(len(doc["edges"]), 12)
            self.assertTrue(all(e["bidirectional"] and e["role"] == "terminal"
                                for e in doc["edges"]))
            pins = {(e["op"], e["to"]) for e in doc["edges"] if e["from"] == "dev:r1"}
            self.assertEqual(pins, {("p", "net:in"), ("n", "net:a")})
            region = {"net:in", "net:0", "net:a", "net:out", "dev:vref", "dev:r1",
                      "dev:c1", "dev:l1", "dev:iload"}
            for direction in ("forward", "reverse"):
                for start in ("net:in", "net:out", "dev:c1"):
                    row = self.trace(deck, direction, start)
                    self.assertEqual(set(row["electrical"]), region)
                    self.assertEqual(len(row["steps"]), 10)
                    self.assertEqual(row["unknown"], [])
                self.assertEqual(self.trace(deck, direction, "net:0")["electrical"], ["net:0"])

    def test_mixed_signal_revisions(self):
        ids = []
        for rev, lane in (("base", 2), ("revised", 3)):
            args = ("--top", "top", f"rtl/{rev}.sv")
            mixed = self.cli("graph", "--circuit", EXAMPLE, *args)
            ids.append([n["id"] for n in mixed["nodes"]])
            self.assertEqual(len(ids[-1]), len(set(ids[-1])))
            self.assertIn("bridge:cmp1", ids[-1])
            self.assertIn("bridge:mon1", ids[-1])
            row = self.trace(EXAMPLE, "forward", "net:sensor", *args)
            self.assertEqual(row["target_id"], "net:sensor")
            for step in row["steps"]:
                self.assertIn(step["from_id"], ids[-1])
                self.assertIn(step["to_id"], ids[-1])
            self.assertEqual(row["outputs"], [f"top.y[{lane}]"])
            self.assertEqual(row["state_stops"], [f"top.q[{lane}]"])
            self.assertIn("bridge:cmp1", row["electrical"])
            self.assertEqual("net:monitor" in row["electrical"], rev == "base")
            self.assertEqual("dev:rload" in row["electrical"], rev == "base")
            self.assertEqual({s["site"]["line"] for s in row["steps"] if s["role"] == "adc"}, {6})
            self.assertIn(("bridge:cmp1", "top.b[6]"), {(s["from"], s["to"]) for s in row["steps"]})
            monitor = self.trace(EXAMPLE, "reverse", "net:monitor", *args)
            self.assertIn("bridge:mon1", monitor["electrical"])
            self.assertEqual("net:sensor" in monitor["electrical"], rev == "base")
            self.assertEqual(monitor["inputs"],
                             ["top.b[6]" if rev == "base" else "top.b[5]", "top.mask[2]"])
            self.assertEqual(self.trace(EXAMPLE, "forward", "net:monitor", *args)["outputs"], [])
            q = self.trace(EXAMPLE, "reverse", f"top.q[{lane}]", *args, "--through-state", "1")
            self.assertIn("net:sensor", q["electrical"])
            self.assertNotIn("net:monitor", q["electrical"])
            self.assertIn("top.clk[0]", q["inputs"])
        self.assertEqual(ids[0], ids[1])

    def test_feedback_and_source_order(self):
        with tempfile.TemporaryDirectory() as temp:
            deck = Path(temp) / "loop.cir"
            args = ("--top", "top", "rtl/base.sv")
            lines = ["* rtlq: dac D1 top.y[2] fb", "* rtlq: adc A1 sense top.b[6]",
                     "R1 fb sense 1k", "C1 sense 0 1n"]
            ids = []
            for order in (lines, list(reversed(lines))):
                deck.write_text("loop\n" + "\n".join(order) + "\n.end\n", encoding="utf-8")
                ids.append([n["id"] for n in self.cli("graph", "--circuit", str(deck), *args)["nodes"]])
                row = self.trace(deck, "forward", "top.b[6]", *args)
                self.assertEqual(row["outputs"], ["top.y[2]"])
                self.assertEqual(row["unknown"], [])
                self.assertIn("bridge:d1", row["electrical"])
                self.assertIn("bridge:a1", row["electrical"])
                self.assertLess(len(row["steps"]), 20)
            self.assertEqual(ids[0], ids[1])

    def test_same_net_at_two_register_depths(self):
        # The short path uses the only available register crossing. The longer
        # combinational path must still cross the resistor and reach the last flop.
        with tempfile.TemporaryDirectory() as temp:
            sv = Path(temp) / "two_paths.sv"
            sv.write_text("module top(input logic a, clk, sample, output logic fast, slow, q);\n"
                          "logic b, c; assign b = a; assign c = b; assign slow = c;\n"
                          "always_ff @(posedge clk) begin fast <= a; q <= sample; end\n"
                          "endmodule\n", encoding="utf-8")
            deck = Path(temp) / "two_paths.cir"
            deck.write_text("two paths\nR1 fast sense 5k\nR2 slow fast 10k\n"
                            "* rtlq: dac d1 top.fast fast\n"
                            "* rtlq: dac d2 top.slow slow\n"
                            "* rtlq: adc a1 sense top.sample\n.end\n", encoding="utf-8")
            row = self.trace(deck, "forward", "top.a", "--top", "top", str(sv),
                             "--through-state", "1")
            self.assertEqual(row["outputs"], ["top.fast[0]", "top.q[0]", "top.slow[0]"])
            self.assertEqual(row["state_stops"], ["top.q[0]"])
            self.assertEqual({s["state_depth"] for s in row["steps"] if s["to"] == "top.q[0]"},
                             {0, 1})
            self.assertEqual(row["unknown"], [])

    def test_invalid_circuit(self):
        with tempfile.TemporaryDirectory() as temp:
            deck = Path(temp) / "bad.cir"
            for bad in ("* rtlq: adc c missing top.b[6]", "* rtlq: adc c 0 top.b[6]",
                        "* rtlq: adc c n top.y[2]", "* rtlq: adc c n top.b[8]",
                        "* rtlq: dac d top.b[6] n", "* rtlq: adc c n top.b",
                        "* rtlq: adc c n top.b[2]\n* rtlq: adc d n top.b[2]",
                        "r1 N 0 1k", "R2 n 0 0", "C1 n 0 nan", "XU1 n 0 unknown",
                        ".include test.cir", "R3 n 0 1xyz"):
                with self.subTest(bad=bad):
                    deck.write_text(f"title\nR1 n 0 5\n{bad}\n.end\n", encoding="utf-8")
                    doc = self.cli("graph", "--circuit", str(deck), "--top", "top",
                                   "rtl/base.sv", expect=3)
                    self.assertEqual(doc["code"], "BUILD_ERROR")
                    self.assertIn("bad.cir:", doc["message"])


if __name__ == "__main__":
    EXE = Path(sys.argv.pop(1)).resolve()
    unittest.main(verbosity=2)
