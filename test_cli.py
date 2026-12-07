import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent
ORDERS = "po_id,line_id,supplier,ordered_on,promised_on,quantity\n"
RECEIPTS = "receipt_id,po_id,line_id,received_on,quantity\n"


class Cli(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.bin = str(Path(cls.tmp.name) / "leadtime")
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", "-Wall", "-Wextra",
                        "-Wpedantic", "-Werror", str(ROOT/"main.cpp"), "-o", cls.bin],
                       check=True)

    def call(self, orders=None, receipts=None, cutoff="2026-11-25"):
        with tempfile.TemporaryDirectory() as d:
            o, r = Path(d)/"orders.csv", Path(d)/"receipts.csv"
            o.write_text(orders if orders is not None else (ROOT/"examples/orders.csv").read_text())
            r.write_text(receipts if receipts is not None else (ROOT/"examples/receipts.csv").read_text())
            return subprocess.run([self.bin, "--orders", str(o), "--receipts", str(r),
                                   "--as-of", cutoff, "--json"], capture_output=True, text=True)

    def test_demo_partial_late_and_future(self):
        result = self.call()
        self.assertEqual(result.returncode, 0, result.stderr)
        rpt = json.loads(result.stdout)
        self.assertEqual((rpt["future_orders"], rpt["future_receipts"]), (1, 2))
        s = rpt["suppliers"][0]
        self.assertEqual((s["promises_due"], s["promises_met"], s["open_overdue"]), (3,1,1))
        self.assertEqual((s["completed_lead_days_p50"], s["completed_lead_days_p90"]), (9,12))
        partial = next(l for l in rpt["lines"] if l["po_id"] == "PO-121")
        self.assertEqual((partial["received_quantity"], partial["completed_on"]), (50,None))
        self.assertEqual(s["supplier"], "North Harbor, Ltd.")

    def test_asof_reclassifies_completion(self):
        rpt = json.loads(self.call(cutoff="2026-12-01").stdout)
        line = next(l for l in rpt["lines"] if l["po_id"] == "PO-121")
        self.assertEqual((line["status"],line["lead_days"]), ("complete_late",27))

    def test_no_due_denominator(self):
        sunset = json.loads(self.call().stdout)["suppliers"][-1]
        self.assertIsNone(sunset["on_time_percent"])
        self.assertIsNone(sunset["completed_lead_days_p90"])

    def test_cutoff_is_inclusive(self):
        rpt = json.loads(self.call(cutoff="2026-11-10").stdout)
        north = rpt["suppliers"][0]
        self.assertEqual((north["promises_due"],north["promises_met"],north["open_due_today"]), (2,1,1))

    def test_validation(self):
        tiny = ORDERS + "P,1,T,2026-10-01,2026-10-03,1\n"
        for orders, receipts, problem in [
            (tiny + tiny.splitlines()[1]+"\n", RECEIPTS, "duplicate purchase order line"),
            (tiny, RECEIPTS+"R,P,2,2026-10-02,1\n", "unknown purchase order line"),
            (tiny, RECEIPTS+"R,P,1,2026-09-02,1\n", "precedes purchase order"),
            (tiny, RECEIPTS+"R,P,1,2026-10-02,2\n", "exceed ordered quantity"),
            (tiny, RECEIPTS+"R,P,1,2026-10-02,1\nR,P,1,2026-10-02,1\n", "duplicate receipt_id"),
            (tiny.replace("2026-10-03","2026-02-29"), RECEIPTS, "YYYY-MM-DD"),
            (tiny.replace(",1\n",",0\n"), RECEIPTS, "positive integer"),
            (tiny.replace(",T,",',"T,'), RECEIPTS, "unterminated quoted field"),
        ]:
            with self.subTest(problem=problem):
                result = self.call(orders, receipts)
                self.assertEqual(result.returncode,1)
                self.assertIn(problem, result.stderr)
                self.assertEqual(result.stdout,"")

    def test_bom_crlf_quotes_header_order(self):
        text = '\ufeffsupplier,po_id,line_id,ordered_on,promised_on,quantity\r\n"North, ""Ltd.""",P,1,2026-10-01,2026-10-03,1\r\n'
        data = json.loads(self.call(text,RECEIPTS).stdout)
        self.assertEqual(data["suppliers"][0]["supplier"],'North, "Ltd."')

    def test_large_quantity_no_overflow(self):
        text = ORDERS + "P,1,T,2026-10-01,2026-10-03,9223372036854775807\n"
        receipts = RECEIPTS + "R,P,1,2026-10-02,9223372036854775807\nS,P,1,2026-10-02,1\n"
        self.assertIn("exceed ordered quantity",self.call(text,receipts).stderr)


if __name__ == "__main__":
    unittest.main()
