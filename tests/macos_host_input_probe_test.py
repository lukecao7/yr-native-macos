# SPDX-License-Identifier: GPL-3.0-only
"""Offline checks for the optional drawable comparison evidence."""

import unittest

from macos_host_input_probe import read_drawable_comparison


class DrawableComparisonTest(unittest.TestCase):
    def setUp(self):
        self.records = {
            "FIXTURE_DRAWABLE_CONFIG": "2 2 3 3 5 1 0",
            "FIXTURE_DRAWABLE_FINAL": "2 1280 960 1 0",
            "FIXTURE_DRAWABLE_DISPLAY": "1 2.0 1280 800 2560 1600 60.0",
        }
        self.changed = {"commitBegin": 1.0, "gpuStart": 1.003, "gpuEnd": 1.005,
                        "gpuCallback": 1.006, "presentedAt": 1.020}

    def comparison(self, requested=2):
        return read_drawable_comparison(self.records.__getitem__, requested, 1,
                                        {"viewportWidth": 1024, "viewportHeight": 768},
                                        {"source": "cv-display-link", "requestedIntervalNs": 16666667},
                                        self.changed)

    def test_layer_limit_and_gpu_interval_are_read_back(self):
        for count in (2, 3):
            with self.subTest(count=count):
                self.records["FIXTURE_DRAWABLE_CONFIG"] = f"{count} {count} 3 3 5 1 0"
                self.records["FIXTURE_DRAWABLE_FINAL"] = f"{count} 1280 960 1 0"
                result = self.comparison(count)
                self.assertEqual(result["adoptedMaximumDrawables"], count)
                self.assertEqual(result["cpuBufferSlots"], 3)
                self.assertEqual(result["commandQueueCapacity"], 3)
                self.assertAlmostEqual(result["gpuEndToPresentedMs"], 15)

    def test_actual_layer_limit_disagrees_at_start_or_exit(self):
        cases = {"FIXTURE_DRAWABLE_CONFIG": "2 3 3 3 5 1 0",
                 "FIXTURE_DRAWABLE_FINAL": "3 1280 960 1 0"}
        for record, text in cases.items():
            with self.subTest(record=record):
                original = self.records[record]
                self.records[record] = text
                with self.assertRaisesRegex(ValueError, "drawable limit disagrees"):
                    self.comparison()
                self.records[record] = original

    def test_queue_capacity_must_stay_fixed(self):
        self.records["FIXTURE_DRAWABLE_CONFIG"] = "2 2 3 2 5 1 0"
        with self.assertRaisesRegex(ValueError, "command queue capacity"):
            self.comparison()

    def test_presentation_must_follow_gpu_end(self):
        self.changed["presentedAt"] = 1.004
        with self.assertRaisesRegex(ValueError, "Invalid GPU timestamps"):
            self.comparison()


if __name__ == "__main__":
    unittest.main()
