"""Black-box checks for AC phasors, time steps, mixed-signal events and exports."""
import cmath
import csv
import io
import json
import math
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
CLI = Path(sys.argv[1]).resolve()
FRONTEND = Path(sys.argv[2]).resolve() if len(sys.argv) > 2 and sys.argv[2] else None
RC = ("--circuit", "examples/rc.cir", "--source", "Vin", "--target", "net:out")
AC = ("ac", *RC, "--start", "1", "--stop", "1MEG")
TRAN = ("tran", *RC, "--step", "1u", "--stop", "500u", "--to", "1.8")
SENSOR = ("--circuit", "examples/sensor.cir", "--source", "dev:v1")
PULSE = ("tran", *SENSOR, "--target", "net:sense", "--target", "bridge:cmp1",
         "--target", "net:monitor", "--target", "bridge:mon1", "--to", "0",
         "--delay", "50u", "--width", "300u", "--step", "1u", "--stop", "700u",
         "--adc", "cmp1=900m", "--dac", "mon1=0,1.8", "--set", "top.b[5]=0")


class WaveTests(unittest.TestCase):
    def cli(self, *args, expected=0, stdin=None):
        command = [CLI, *args]
        p = subprocess.run(command, cwd=ROOT, input=stdin, encoding="utf-8",
                           capture_output=True, timeout=20)
        self.assertEqual(p.returncode, expected, (command, p.stdout[:400], p.stderr))
        return p.stdout

    def doc(self, *args, expected=0, stdin=None):
        result = json.loads(self.cli(*args, "--json", expected=expected, stdin=stdin))
        self.assertEqual(result["schema"], "rtlq/phase4")
        if expected:
            self.assertEqual(result["status"], "error")
            self.assertNotIn("samples", result)
            self.assertNotIn("waves", result)
            self.assertEqual(result["code"], {2: "USAGE", 3: "BUILD_ERROR", 4: "TARGET_ERROR",
                                              5: args[0].upper() + "_ERROR"}[expected])
        else:
            self.assertEqual(result["status"], "ok")
            self.assertEqual(result["analysis"], args[0])
        return result

    def test_rc_low_pass(self):
        doc = self.doc(*AC, "--points", "601")
        self.assertEqual(doc["unit"], "V/V")
        self.assertIsNone(doc["lower_half_power_hz"])
        self.assertAlmostEqual(doc["upper_half_power_hz"], 1 / (2 * math.pi * 1e-4), delta=0.1)
        samples = doc["samples"]
        self.assertEqual(len(samples), 601)
        self.assertEqual(samples[0]["frequency_hz"], 1)
        self.assertEqual(samples[-1]["frequency_hz"], 1e6)
        for i, s in enumerate(samples):
            hz = 10 ** (i / 100)
            z = 1 / (1 + 2j * math.pi * hz * 1e-4)
            self.assertAlmostEqual(s["frequency_hz"] / hz, 1, places=12)
            self.assertAlmostEqual(s["real"], z.real, places=12)
            self.assertAlmostEqual(s["imag"], z.imag, places=12)
            self.assertAlmostEqual(s["magnitude"], abs(z), places=12)
            self.assertAlmostEqual(s["db"], 20 * math.log10(abs(z)), places=9)
            self.assertAlmostEqual(s["phase_deg"], math.degrees(cmath.phase(z)), places=9)

    def test_rlc_band_pass_and_current(self):
        args = ("ac", "--circuit", "examples/rlc.cir", "--source", "vin",
                "--start", "1k", "--stop", "10k", "--points", "1001")
        doc = self.doc(*args, "--target", "net:out")
        # Series RLC. Maximum across R occurs at resonance. Half power at |X| = R.
        r, l, c = 100, 0.01, 1e-7
        self.assertAlmostEqual(doc["peak_hz"], 1 / (2 * math.pi * math.sqrt(l * c)), delta=6)
        for sign, side in ((-1, "lower"), (1, "upper")):
            expected = (math.sqrt(r*r + 4*l/c) + sign*r) / (4 * math.pi * l)
            self.assertAlmostEqual(doc[side + "_half_power_hz"], expected, delta=0.15)
        current = self.doc(*args, "--target", "dev:Rload")
        self.assertEqual(current["unit"], "A/V")
        self.assertAlmostEqual(current["peak_magnitude"] * r, doc["peak_magnitude"])

    def test_zero_transfer(self):
        args = ("ac", "--circuit", "examples/rc.cir", "--source", "vin", "--target", "net:0",
                "--start", "1", "--stop", "1K", "--points", "2")
        doc = self.doc(*args)
        self.assertIsNone(doc["peak_hz"])
        self.assertIsNone(doc["upper_half_power_hz"])
        for s in doc["samples"]:
            self.assertEqual(s["magnitude"], 0)
            self.assertIsNone(s["db"])
            self.assertIsNone(s["phase_deg"])
        self.assertIn("No finite samples", self.cli(*args, "--svg"))

    def test_rc_step_and_convergence(self):
        doc = self.doc(*TRAN, "--target", "dev:C1", "--target", "dev:vin")
        self.assertEqual(doc["method"], "backward_euler")
        self.assertEqual(doc["initial"], 0)
        self.assertEqual(doc["source_unit"], "V")
        self.assertEqual(len(doc["time_s"]), 501)
        self.assertEqual(doc["transitions"], [])
        out, cap, source = doc["waves"]
        self.assertAlmostEqual(out["final_dc"], 1.8)
        self.assertAlmostEqual(out["settling_2pct_s"], math.ceil(math.log(50) / math.log1p(0.01)) * 1e-6)
        self.assertIsNone(cap["settling_2pct_s"])
        for i, t in enumerate(doc["time_s"]):
            self.assertAlmostEqual(t, i * 1e-6)
            expected = 1.8 * (1 - (100/101)**i)
            self.assertAlmostEqual(out["values"][i], expected, places=11)
            self.assertAlmostEqual(cap["values"][i], (1.8 - expected)/1000 if i else 0, places=12)
            self.assertAlmostEqual(source["values"][i], -cap["values"][i], places=12)
        coarse = self.doc("tran", *RC, "--step", "10u", "--stop", "100u", "--to", "1.8")
        self.assertIsNone(coarse["waves"][0]["settling_2pct_s"])
        exact = 1.8 * (1 - math.exp(-1))
        self.assertLess(abs(out["values"][100] - exact),
                        abs(coarse["waves"][0]["values"][-1] - exact) / 8)

    def test_pulse_edges_and_short_final_step(self):
        # A two-microsecond pulse shorter than a single nominal sample interval.
        doc = self.doc("tran", *RC, "--to", "-1", "--delay", "3u", "--width", "2u",
                       "--step", "10u", "--stop", "19u")
        self.assertEqual([round(t * 1e6) for t in doc["time_s"]], [0, 3, 5, 15, 19])
        self.assertIsNone(doc["waves"][0]["final_dc"])
        v = -2/102
        for actual, expected in zip(doc["waves"][0]["values"], [0, 0, v, v/1.1, v/1.1/1.04]):
            self.assertAlmostEqual(actual, expected, places=12)

    def test_csv_svg_and_text(self):
        self.assertIn("half-power", self.cli(*AC))
        self.assertIn("backward Euler", self.cli(*TRAN))
        for args in (AC, TRAN):
            doc = self.doc(*args)
            table = list(csv.reader(io.StringIO(self.cli(*args, "--csv"))))
            if args == AC:
                self.assertEqual(len(table), 102)
                self.assertEqual(table[0], ["frequency_hz", "real", "imag", "magnitude", "db", "phase_deg"])
                for row, sample in zip(table[1:], doc["samples"]):
                    self.assertEqual(list(map(float, row)), [sample[k] for k in table[0]])
            else:
                self.assertEqual(table[0], ["time_s", "net:out[V]"])
                self.assertEqual([float(row[1]) for row in table[1:]], doc["waves"][0]["values"])
            svg = ET.fromstring(self.cli(*args, "--svg"))
            ns = "{http://www.w3.org/2000/svg}"
            self.assertEqual(svg.tag, ns + "svg")
            self.assertIn("Frequency (Hz, log scale)" if args == AC else "Time (µs)",
                          "".join(svg.itertext()))
            self.assertEqual(len(svg.findall(ns + "g")), 2 if args == AC else 1)
            self.assertTrue(any("L" in p.get("d", "") for p in svg.iter(ns + "path")))

    def test_errors(self):
        for args in ((*AC, "--points", "1"), (*AC, "--points", "10002"), (*AC, "--csv"),
                     (*AC, "--target", "net:in"), (*AC, "--step", "1n"),
                     (*TRAN, "--width", "0"), (*TRAN, "--delay", "500u"),
                     (*TRAN, "--to", "2"), (*TRAN, "--target", "net:out"),
                     ("tran", *RC, "--step", "1n", "--stop", "1", "--to", "1"),
                     ("ac", *RC, "--start", "0", "--stop", "100"),
                     ("ac", *RC, "--start", "10", "--stop", "10")):
            with self.subTest(args=args):
                self.doc(*args, expected=2)
        self.doc(*TRAN, "--target", "net:absent", expected=4)
        self.doc("ac", "--circuit", "examples/rc.cir", "--source", "R1", "--start", "1",
                 "--stop", "10", "--target", "net:out", expected=4)
        with tempfile.TemporaryDirectory() as folder:
            bad = Path(folder) / "bad.cir"
            bad.write_text("Floating\nV1 in 0 1\nR1 a b 1k\n.end\n", encoding="utf-8")
            rest = ("--circuit", bad, "--source", "v1", "--target", "net:a", "--stop", "1")
            self.doc("ac", *rest, "--start", "1m", expected=5)
            self.doc("tran", *rest, "--step", "1m", "--to", "2", expected=5)

    @unittest.skipUnless(FRONTEND, "Pass an RTLQ frontend for the SystemVerilog fixtures")
    def test_sensor_revisions(self):
        for rev in ("base", "revised"):
            rtl = ("--top", "top", f"rtl/{rev}.sv")
            snapshot = subprocess.check_output([FRONTEND, "graph", *rtl, "--json"],
                                               cwd=ROOT, encoding="utf-8", timeout=15)
            active = (*PULSE, "--set", "top.mask[2]=1")
            doc = self.doc(*active, "--rtl-graph", "-", stdin=snapshot)
            if CLI == FRONTEND:
                self.assertEqual(doc, self.doc(*active, *rtl))
            self.assertEqual(len(doc["time_s"]), 701)
            self.assertEqual(doc["top"], "top")
            sense, adc, monitor, dac = (w["values"] for w in doc["waves"])
            self.assertEqual(adc, [int(x >= 0.9) for x in sense])
            self.assertEqual(dac, adc if rev == "base" else [0] * len(adc))
            self.assertEqual(monitor, [1.8 * bit for bit in dac])
            events = doc["transitions"]
            self.assertEqual([e["index"] for e in events if e["kind"] == "adc"], [120, 415])
            self.assertEqual([e["index"] for e in events if e["kind"] == "dac"],
                             [120, 415] if rev == "base" else [])
            for event in events:
                i = event["index"]
                self.assertEqual(event["previous_time_s"], doc["time_s"][i-1])
                self.assertEqual(event["time_s"], doc["time_s"][i])
                self.assertEqual(event["bit"], bool(adc[i]))
            blocked = self.doc(*PULSE, "--set", "top.mask[2]=0", "--rtl-graph", "-", stdin=snapshot)
            self.assertFalse(any(blocked["waves"][2]["values"]))
            self.doc(*PULSE, "--rtl-graph", "-", stdin=snapshot, expected=5)
            ac = self.doc("ac", *SENSOR, "--target", "net:monitor", "--start", "1",
                          "--stop", "1k", "--rtl-graph", "-", stdin=snapshot)
            self.assertEqual(ac["peak_magnitude"], 0)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]], verbosity=2)
