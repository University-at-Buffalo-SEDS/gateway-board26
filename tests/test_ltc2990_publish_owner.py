import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def function_body(source: str, signature: str) -> str:
    start = source.index(signature)
    brace = source.index("{", start)
    depth = 0
    for index in range(brace, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[brace:index + 1]
    raise AssertionError(f"unterminated {signature}")


class Ltc2990PublishOwnerTest(unittest.TestCase):
    """The 4 KiB acquisition thread must never enter the router: a publish
    that meets an over-budget TX queue runs SEDSnet's queue eviction, which
    needs about 4.9 KB of stack on its own."""

    def test_acquisition_thread_only_stages(self):
        data_acq = (ROOT / "Core/Src/data_acq.c").read_text()
        self.assertIsNone(re.search(r"\blog_\w+\s*\(", data_acq))
        ltc = (ROOT / "Core/Src/ltc2990.c").read_text()
        for name in ("telemetry_ltc2990_update_voltage", "telemetry_ltc2990_update_current",
                     "telemetry_ltc2990_note_init_failed"):
            body = function_body(ltc, f"void {name}(")
            self.assertIsNone(re.search(r"\blog_\w+\s*\(", body), name)

    def test_worker_publishes_staged_values(self):
        ltc = (ROOT / "Core/Src/ltc2990.c").read_text()
        body = function_body(ltc, "void telemetry_ltc2990_publish_pending(")
        self.assertIn("SEDS_DT_BATTERY_VOLTAGE", body)
        self.assertIn("SEDS_DT_BATTERY_CURRENT", body)
        worker = (ROOT / "Core/Src/telemetry_thread.c").read_text()
        self.assertIn("telemetry_ltc2990_publish_pending();",
                      function_body(worker, "void telemetry_thread_entry("))
        self.assertIn("g_data_acq_stack_remaining", worker)


if __name__ == "__main__":
    unittest.main()
