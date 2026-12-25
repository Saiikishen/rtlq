"""DC system tests. An optional second binary supplies the real Slang frontend."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CLI = Path(sys.argv[1]).resolve()
FRONTEND = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 and sys.argv[2] else None
DUAL = ("--circuit", "examples/dual_sensor.cir", "--adc", "high=1.5",
        "--adc", "low=1500m", "--dac", "mon=0,1.8")
MASK = ("--set", "top.mask[2]=1")


def tiny_graph():
    """A one-bit wire. Mixed-signal tests can run even without Slang installed."""
    return {
        "schema": "rtlq/phase2", "analysis": "structural", "status": "ok", "top": "t",
        "nodes": [{"id": "sig:t." + path, "path": "t." + path, "width": 1, "kind": kind,
                   "opaque": False, "output": kind == "output"}
                  for path, kind in (("a", "input"), ("y", "output"))],
        "edges": [{"from": "sig:t.a", "to": "sig:t.y", "role": "data", "op": "assign",
                   "src_low": 0, "dst_low": 0, "width": 1, "bidirectional": False,
                   "broadcast": False, "site": {"file": "wire.sv", "line": 2}}],
    }


class OperatingPoint(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="rtlq dc ")
        self.addCleanup(temp.cleanup)
        self.deck = Path(temp.name) / "test.cir"

    def call(self, *args, command="dc", graph=None, expected=0):
        if graph is not None:
            args = (*args, "--rtl-graph", "-")
        cmd = [str(CLI), command, *map(str, args), "--json"]
        result = subprocess.run(cmd, cwd=ROOT, timeout=15, capture_output=True, encoding="utf-8",
                                input=json.dumps(graph) if graph is not None else None)
        self.assertEqual(result.returncode, expected, (cmd, result.stdout, result.stderr))
        doc = json.loads(result.stdout)
        self.assertEqual(doc["schema"], "rtlq/phase3" if command == "dc" else "rtlq/phase2")
        if expected:
            self.assertEqual(doc["status"], "error")
            self.assertEqual(doc["code"], {2: "USAGE", 3: "BUILD_ERROR", 4: "TARGET_ERROR",
                                           5: "DC_ERROR"}[expected])
            self.assertNotIn("volts", doc)
        else:
            self.assertEqual(doc["status"], "ok")
        return doc

    def circuit(self, body):
        self.deck.write_text("Test\n" + body + "\n.end\n", encoding="utf-8")
        return ("--circuit", self.deck)

    def test_two_dividers(self):
        doc = self.call("--circuit", "examples/divider.cir")
        self.assertEqual(doc["analysis"], "dc")
        self.assertEqual(doc["reference"], "net:0")
        self.assertAlmostEqual(doc["volts"]["net:xhigh/tap"], 2.0)
        self.assertAlmostEqual(doc["volts"]["net:xlow/tap"], 1.0)
        self.assertAlmostEqual(doc["amps"]["dev:vref"], -0.002)
        self.assertEqual(doc["amps"]["dev:xlow/cfilter"], 0.0)
        self.assertEqual(doc["logic"], {})
        self.assertEqual(doc["dac"], [])
        self.assertEqual(doc["adc"], [])

    def test_prefixes_signs_and_short(self):
        args = self.circuit("I1 0 a 2u\nL1 a b 5m\nR1 b 0 1MEG\nVref c 0 -200M")
        doc = self.call(*args)
        self.assertAlmostEqual(doc["volts"]["net:a"], 2.0)
        self.assertAlmostEqual(doc["volts"]["net:b"], 2.0)
        self.assertAlmostEqual(doc["volts"]["net:c"], -0.2)
        self.assertAlmostEqual(doc["amps"]["dev:l1"], 2e-6)
        text = subprocess.check_output([CLI, "dc", *args], cwd=ROOT, encoding="utf-8")
        self.assertIn("net:b = 2 V", text)
        self.assertIn("dev:l1 = 2e-06 A", text)

    def test_invalid_requests(self):
        self.call(expected=2)
        cases = [("--adc", "high=nan"), ("--dac", "mon=3,0"), ("--set", "t.a=X"),
                 ("--set", "t.a=0", "--set", "t.a=1"), ("--adc", "a=0", "--adc", "A=1"),
                 ("--rtl-graph", "test.json", "--top", "top", "rtl/base.sv")]
        for args in cases:
            with self.subTest(args=args):
                self.call("--circuit", "examples/divider.cir", *args, expected=2)
        for body in ("C1 x 0 2p", "R1 a b 1k", "V1 x 0 1\nV2 x 0 2"):
            with self.subTest(body=body):
                self.call(*self.circuit(body), expected=5)
        self.call(*self.circuit("V1 in 0 1e305T"), expected=3)
        self.call("--circuit", "examples/divider.cir", "--adc", "bad=1", expected=5)

    def test_snapshot_validation(self):
        good = tiny_graph()
        self.assertEqual(self.call(command="graph", graph=good), good)
        for key, value in (("schema", "other"), ("nodes", good["nodes"] * 2),
                           ("edges", [dict(good["edges"][0], width=2)]),
                           ("edges", [dict(good["edges"][0], op="fake")]),
                           ("nodes", [dict(good["nodes"][0], kind="net")])):
            with self.subTest(key=key):
                self.call(command="graph", graph={**good, key: value}, expected=3)
        self.deck.write_text("{", encoding="utf-8")
        self.call("--rtl-graph", self.deck, command="graph", expected=3)

    def test_threshold_and_nonzero_low(self):
        args = self.circuit("V1 s 0 700m\nR1 m 0 10k\n* rtlq: adc a s t.a\n* rtlq: dac d t.y m")
        for threshold, level in (("700m", 1.2), ("701m", -0.5)):
            doc = self.call(*args, "--adc", "a=" + threshold, "--dac", "d=-0.5,1.2", graph=tiny_graph())
            self.assertAlmostEqual(doc["volts"]["net:m"], level)
            self.assertAlmostEqual(doc["amps"]["bridge:d"], -level / 10000)
        self.call(*args, "--dac", "d=0,1", graph=tiny_graph(), expected=5)
        self.call(*args, "--adc", "a=0", graph=tiny_graph(), expected=5)
        settings = ("--adc", "a=0", "--dac", "d=0,1")
        self.call(*args, *settings, "--set", "t.a=1", graph=tiny_graph(), expected=5)
        self.call(*args, *settings, "--set", "t.y=1", graph=tiny_graph(), expected=4)
        self.call(*args, *settings, graph=dict(tiny_graph(), status="partial"), expected=5)

    def test_feedback_unique_and_ambiguous(self):
        args = self.circuit("R1 feedback 0 5k\n* rtlq: adc a feedback t.a\n* rtlq: dac d t.y feedback")
        doc = self.call(*args, "--adc", "a=2", "--dac", "d=0,1", graph=tiny_graph())
        self.assertEqual(doc["volts"]["net:feedback"], 0)
        bad = self.call(*args, "--adc", "a=0.5", "--dac", "d=0,1", graph=tiny_graph(), expected=5)
        self.assertIn("Multiple consistent", bad["message"])

    def test_multiple_drives_and_limit(self):
        def loads(count):
            netlist, settings = [], ["--set", "t.a=1"]
            for i in range(count):
                netlist.extend((f"R{i} n{i} 0 1k", f"* rtlq: dac d{i} t.y n{i}"))
                settings.extend(("--dac", f"d{i}=0,{i + 1}"))
            return (*self.circuit("\n".join(netlist)), *settings)

        result = self.call(*loads(6), graph=tiny_graph())
        self.assertEqual(len(result["dac"]), 6)
        for i in range(6):
            self.assertAlmostEqual(result["volts"][f"net:n{i}"], i + 1)
            self.assertAlmostEqual(result["amps"][f"bridge:d{i}"], -(i + 1) / 1000)
        error = self.call(*loads(7), graph=tiny_graph(), expected=5)
        self.assertIn("6 DACs", error["message"])

    def test_logic_cycle_or_missing_driver(self):
        args = self.circuit("R1 m 0 1k\n* rtlq: dac d t.y m")
        graph = tiny_graph()
        graph["edges"][0]["from"] = "sig:t.y"
        cycle = self.call(*args, "--dac", "d=0,1", graph=graph, expected=5)
        self.assertIn("Combinational cycle", cycle["message"])
        graph["edges"].clear()
        missing = self.call(*args, "--dac", "d=0,1", graph=graph, expected=5)
        self.assertIn("Undriven", missing["message"])

    @unittest.skipUnless(FRONTEND, "Pass an RTLQ frontend to elaborate the SystemVerilog fixtures")
    def test_mixed_signal_revisions(self):
        for revision, level in (("base", 1.8), ("revised", 0.0)):
            with self.subTest(revision=revision):
                rtl = ("--top", "top", f"rtl/{revision}.sv")
                graph = json.loads(subprocess.check_output([FRONTEND, "graph", *rtl, "--json"],
                                                           cwd=ROOT, timeout=15))
                self.assertEqual(self.call(command="graph", graph=graph), graph)
                path = self.deck.with_suffix(".json")
                path.write_text(json.dumps(graph), encoding="utf-8")
                doc = self.call(*DUAL, *MASK, "--rtl-graph", path)
                if FRONTEND == CLI:
                    self.assertEqual(doc, self.call(*DUAL, *MASK, *rtl))
                self.assertEqual([c["bit"] for c in doc["adc"]], [True, False])
                self.assertEqual(doc["logic"]["sig:top.y[2]"], level > 0)
                self.assertAlmostEqual(doc["volts"]["net:monitor"], level)
                self.assertAlmostEqual(doc["amps"]["dev:rload"], level / 10000)
                self.assertAlmostEqual(doc["amps"]["bridge:mon"], -level / 10000)
                blocked = self.call(*DUAL, "--set", "top.mask[2]=0", graph=graph)
                self.assertEqual(blocked["volts"]["net:monitor"], 0)
                missing = self.call(*DUAL, graph=graph, expected=5)
                self.assertIn("top.mask[2]", missing["message"])
                trace = self.call("--circuit", "examples/dual_sensor.cir", "--target", "net:monitor",
                                  "--direction", "reverse", graph=graph, command="trace")
                inputs = trace["traces"][0]["inputs"]
                self.assertEqual(inputs, ["top.b[6]" if level else "top.b[5]", "top.mask[2]"])
                old = self.call("--circuit", "examples/sensor.cir", "--adc", "cmp1=900m",
                                "--dac", "mon1=0,1.8", *MASK, "--set", "top.b[5]=0", graph=graph)
                self.assertAlmostEqual(old["volts"]["net:monitor"], level)
                args = self.circuit("Rload out 0 2k\n* rtlq: dac q top.q[2] out")
                self.call(*args, "--dac", "q=0,2", graph=graph, expected=5)
                held = self.call(*args, "--dac", "q=0,2", "--set", "top.q[2]=1", graph=graph)
                self.assertEqual(held["volts"]["net:out"], 2)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
