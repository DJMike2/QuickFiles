"""Offline checks for the Qwen benchmark report."""
import unittest

from tools.llama.ci import CASES, benchmark_summary


def batch(name):
    return {"variant": name, "concurrency": 1, "elapsed_seconds": 12.3456,
            "completion_tokens_per_second": 40.001, "results": [{"valid": True} for _ in CASES]}


class BenchmarkSummaryTests(unittest.TestCase):
    def setUp(self):
        self.rows = [batch("cpu"), batch("metal")]
        self.logs = {"cpu": "offloaded 0/34 layers to GPU",
                     "metal": "Apple Paravirtual device\noffloaded 34/34 layers to GPU"}

    def test_cpu_only_build_does_not_require_gpu_logs(self):
        summary = benchmark_summary([batch("default")], "cpu", {})
        self.assertIn("| CPU | 8/8 | 12.35 s | 40.00 | CPU build |", summary)

    def test_metal_summary_includes_placement_and_vm_warning(self):
        summary = benchmark_summary(self.rows, "metal", self.logs)
        self.assertIn("| CPU | 8/8 | 12.35 s | 40.00 | 0/34 |", summary)
        self.assertIn("| Metal | 8/8 | 12.35 s | 40.00 | 34/34 |", summary)
        self.assertIn("virtual Apple GPU", summary)

    def test_offload_must_match_the_requested_backend(self):
        for name, text in (("cpu", "offloaded 1/34 layers to GPU"), ("metal", ""),
                           ("metal", "offloaded 0/34 layers to GPU")):
            with self.subTest(name=name, text=text), self.assertRaisesRegex(ValueError, "placement"):
                benchmark_summary(self.rows, "metal", {**self.logs, name: text})

    def test_missing_batches_and_failed_or_incomplete_responses_are_rejected(self):
        with self.assertRaisesRegex(ValueError, "variants"):
            benchmark_summary(self.rows[:1], "metal", self.logs)
        self.rows[1]["results"][-1]["valid"] = False
        with self.assertRaisesRegex(ValueError, "descriptions"):
            benchmark_summary(self.rows, "metal", self.logs)
        self.rows[1]["results"].pop()
        with self.assertRaisesRegex(ValueError, "descriptions"):
            benchmark_summary(self.rows, "metal", self.logs)
