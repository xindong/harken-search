"""Contract for the UI stall trace QA script's probe window."""

from __future__ import annotations

import unittest

from tools.qa_ui_stall_trace import (
    MAX_PROBE_MS,
    MIN_PROBE_MS,
    effective_probe_ms,
)


class UiStallTraceProbeWindowTests(unittest.TestCase):
    def test_a_requested_probe_is_used_as_is_when_inside_the_window(self):
        self.assertEqual(effective_probe_ms(300), 300)
        self.assertEqual(effective_probe_ms(MIN_PROBE_MS), MIN_PROBE_MS)
        self.assertEqual(effective_probe_ms(MAX_PROBE_MS), MAX_PROBE_MS)

    def test_a_long_request_uses_the_clamped_probe_for_later_checks(self):
        self.assertEqual(effective_probe_ms(5000), MAX_PROBE_MS)
        self.assertLess(effective_probe_ms(5000), 5000)

    def test_a_short_request_never_probes_below_the_minimum(self):
        self.assertEqual(effective_probe_ms(10), MIN_PROBE_MS)


if __name__ == "__main__":
    unittest.main()
