"""End-to-end tests for hierarchical analog decks, without a SystemVerilog frontend."""
from pathlib import Path
import json
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

# Both levels use forward references. The siblings share only the global ground.
PAIRED = """Xleft in1 out1 wrapper PARAMS: load=2k
Xright in2 out2 wrapper
.subckt wrapper src dst params: Load=10k
Xstage src dst divider R={LOAD}
.ends Wrapper
.subckt divider A B r=1k
R1 a Mid {r}
R2 mid b 1MEG
C1 MID 0 10n
.ends"""


class Hierarchy(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.deck = Path(temp.name) / "hierarchy.cir"

    def cli(self, body, command="graph", *args, expect=0):
        self.deck.write_text(f"Hierarchy\n{body}\n.end\n", encoding="utf-8")
        cmd = [str(EXE), command, "--circuit", str(self.deck), *args, "--json"]
        run = subprocess.run(cmd, cwd=ROOT, capture_output=True, timeout=15, encoding="utf-8")
        self.assertEqual(run.returncode, expect, (cmd, run.stdout[:500], run.stderr))
        doc = json.loads(run.stdout)
        self.assertEqual(doc["schema"], "rtlq/phase2")
        self.assertEqual(doc["status"], "ok" if expect == 0 else "error")
        if expect == 3:
            self.assertEqual(doc["code"], "BUILD_ERROR")
            self.assertRegex(doc["message"], r"hierarchy\.cir:\d+:")
        return doc

    def test_nested_parameters_and_positional_ports(self):
        doc = self.cli(PAIRED)
        nodes = {node["id"]: node for node in doc["nodes"]}
        self.assertEqual(len(nodes), 13)  # 6 devices, 4 external nets, 2 local nets and ground
        self.assertEqual(nodes["net:0"]["kind"], "reference")
        self.assertEqual(len(doc["edges"]), 12)
        pins = {(e["from"], e["op"]): e["to"] for e in doc["edges"]}
        for side, index, resistance in (("left", 1, "2k"), ("right", 2, "10k")):
            prefix = f"x{side}/xstage/"
            resistor = nodes[f"dev:{prefix}r1"]
            self.assertEqual(resistor["value"], resistance)
            self.assertEqual(resistor["site"]["line"], 8)
            self.assertEqual(pins[f"dev:{prefix}r1", "p"], f"net:in{index}")
            self.assertEqual(pins[f"dev:{prefix}r1", "n"], f"net:{prefix}mid")
            self.assertEqual(pins[f"dev:{prefix}r2", "p"], f"net:{prefix}mid")
            self.assertEqual(pins[f"dev:{prefix}r2", "n"], f"net:out{index}")
            self.assertEqual(pins[f"dev:{prefix}c1", "n"], "net:0")

        lines = PAIRED.replace("load=2k", "load=5k").splitlines()
        lines[0], lines[1] = lines[1], lines[0]
        revised = self.cli("\n".join(lines))
        self.assertEqual(list(nodes), [n["id"] for n in revised["nodes"]])

    def test_sibling_isolation(self):
        for side, index in (("left", 1), ("right", 2)):
            prefix = f"x{side}/xstage/"
            expected = {f"net:in{index}", f"net:out{index}", "net:0", f"net:{prefix}mid",
                        f"dev:{prefix}r1", f"dev:{prefix}r2", f"dev:{prefix}c1"}
            for direction, target in (("forward", f"net:{prefix}mid"),
                                      ("reverse", f"dev:{prefix}r2")):
                doc = self.cli(PAIRED, "trace", "--direction", direction, "--target", target)
                row, = doc["traces"]
                self.assertEqual(set(row["electrical"]), expected)
                self.assertEqual(len(row["steps"]), 6)
                self.assertEqual(row["unknown"], [])

    def test_invalid_definitions_and_calls(self):
        cases = [
            ("X1 n missing", 2, "Unknown .subckt"),
            (".subckt foo a A\n.ends", 2, "duplicate"),
            (".subckt foo a 0\n.ends", 2, "port"),
            (".subckt foo a\n.ends bar", 3, "Expected .ends"),
            (".subckt foo a\nR1 a 0 1k", 4, "Missing .ends"),
            (".subckt foo a\n.subckt bar a\n.ends\n.ends", 3, "Nested"),
            (".subckt foo a\n.ends\n.subckt FOO b\n.ends", 4, "Duplicate"),
            ("Xtop n foo\n.subckt foo a\nX1 a bar\n.ends\n.subckt bar b\nX2 b foo\n.ends",
             7, "Recursive"),
            (PAIRED.replace("Xright", "XLEFT"), 3, "Duplicate"),
            (PAIRED.replace("in1 out1", "in1"), 2, "port count"),
            (PAIRED.replace("load=2k", "other=2k"), 2, "Unknown parameter"),
            (PAIRED.replace("load=2k", "load=2k LOAD=1"), 2, "Duplicate parameter"),
            (PAIRED.replace("load=2k", "load=-2k"), 8, "xleft/xstage/r1"),
            (PAIRED.replace("{LOAD}", "{missing}"), 5, "Unknown parameter"),
            (PAIRED.replace("{r}", "{r*2}"), 8, "Invalid"),
            ("V1 in 0 1e308T", 2, "range"),
            ("V1 in 0 1e-310f", 2, "range"),
        ]
        for body, line, reason in cases:
            with self.subTest(line=line, reason=reason):
                message = self.cli(body, expect=3)["message"]
                self.assertIn(f"hierarchy.cir:{line}:", message)
                self.assertIn(reason, message)

    def test_expansion_limits(self):
        def chain(levels, fanout=1):
            lines = ["Xroot a cell0"]
            for i in range(levels):
                lines.append(f".subckt cell{i} a")
                if i + 1 == levels:
                    lines.append("R1 a 0 1k")
                else:
                    lines.extend(f"X{j} a cell{i+1}" for j in range(fanout))
                lines.append(".ends")
            return "\n".join(lines)

        self.assertEqual(len(self.cli(chain(32))["edges"]), 2)
        self.assertIn("32 levels", self.cli(chain(33), expect=3)["message"])
        # A small input can request 131,071 instances and 65,536 devices.
        self.assertIn("100000", self.cli(chain(17, fanout=2), expect=3)["message"])


if __name__ == "__main__":
    EXE = Path(sys.argv.pop(1)).resolve()
    unittest.main(verbosity=2)
