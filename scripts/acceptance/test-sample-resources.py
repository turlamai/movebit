"""Portable unit tests for resource evidence calculations (no desktop needed)."""
import importlib.util
import json
from pathlib import Path
import platform
import subprocess
import sys
import tempfile
import unittest

spec = importlib.util.spec_from_file_location(
    "sample_resources", Path(__file__).with_name("sample-resources.py"))
sampler = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sampler)


def row(pid, ppid, birth, cpu=0, rss=1024, threads=None, handles=None):
    return dict(pid=pid, ppid=ppid, birth=birth, cpu=cpu, rss=rss,
                threads=threads, handles=handles)


class ResourceTests(unittest.TestCase):
    def test_cpu_time_formats(self):
        for value, seconds in [
            ("0:00.50", 0.5), ("12:34.56", 754.56),
            ("1:02:03", 3723), ("2-01:02:03", 176523),
        ]:
            self.assertAlmostEqual(sampler.cpu_seconds(value), seconds)
        with self.assertRaises(ValueError):
            sampler.cpu_seconds("123")

    def test_tree_and_reuse(self):
        rows = [row(10, 1, "a"), row(12, 11, "c"), row(11, 10, "b"),
                row(50, 1, "unrelated")]
        birth, tree = sampler.subtree(rows, 10)
        self.assertEqual(birth, "a")
        self.assertEqual(set(tree), {(10, "a"), (11, "b"), (12, "c")})
        with self.assertRaises(RuntimeError):
            sampler.subtree([row(10, 1, "replacement")], 10, birth)
        with self.assertRaises(RuntimeError):
            sampler.subtree([], 10, birth)

    def test_one_core_percentage_and_process_churn(self):
        old = [row(10, 1, "a", 10), row(11, 10, "b", 7)]
        new = [row(10, 1, "a", 13, 2048), row(11, 10, "new", 50)]
        _, a = sampler.subtree(old, 10)
        _, b = sampler.subtree(new, 10)
        first = sampler.metrics(a, None, 0)
        self.assertIsNone(first["cpu_percent_one_core"])
        self.assertIsNone(first["threads"])
        result = sampler.metrics(b, a, 6)
        self.assertEqual(result["cpu_percent_one_core"], 50)
        self.assertEqual(result["arrived"], 1)
        self.assertEqual(result["departed"], 1)
        self.assertEqual(result["rss_bytes"], 3072)
        self.assertEqual(result["processes"], 2)

    def test_optional_counters_and_invalid_cpu(self):
        _, a = sampler.subtree([row(10, 1, "a", 2, threads=4, handles=30)], 10)
        _, b = sampler.subtree([row(10, 1, "a", 1, threads=6, handles=31)], 10)
        self.assertEqual(sampler.metrics(b, None, 0)["handles"], 31)
        self.assertEqual(sampler.metrics(b, None, 0)["threads"], 6)
        with self.assertRaises(RuntimeError):
            sampler.metrics(b, a, 1)

    @unittest.skipUnless(platform.system() in ("Darwin", "Windows"),
                         "native collectors only support the shipped desktop OSes")
    def test_native_collection_smoke(self):
        # A controlled child is independent of the sampler, with no app or
        # personal profile needed. This verifies collection, not app efficiency.
        target = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(180)"])
        try:
            with tempfile.TemporaryDirectory() as tmp:
                output = Path(tmp) / "sample.jsonl"
                command = [sys.executable, str(Path(sampler.__file__)),
                           "--pid", str(target.pid), "--mode", "visible",
                           "--commit", "collector-smoke", "--output", str(output),
                           "--warmup", "0", "--duration", "2", "--interval", "2"]
                subprocess.run(command, check=True, timeout=100)
                records = [json.loads(line) for line in output.read_text(
                    encoding="utf-8").splitlines()]
                self.assertEqual(len(records), 4)
                self.assertEqual(records[0]["root_pid"], target.pid)
                self.assertEqual(records[0]["type"], "metadata")
                self.assertEqual(records[-1], {"type": "complete", "samples": 2})
                first, second = records[1:3]
                self.assertEqual(first["type"], "sample")
                self.assertIsNone(first["cpu_percent_one_core"])
                self.assertEqual(second["type"], "sample")
                self.assertGreaterEqual(second["cpu_percent_one_core"], 0)
                self.assertGreater(second["rss_bytes"], 0)
                self.assertEqual(second["processes"], 1)
                self.assertGreater(second["elapsed_seconds"], first["elapsed_seconds"])
                if platform.system() == "Windows":
                    self.assertGreater(second["threads"], 0)
                    self.assertGreater(second["handles"], 0)
                else:
                    self.assertIsNone(second["threads"])
                    self.assertIsNone(second["handles"])
        finally:
            target.terminate()
            target.wait(timeout=15)

class SummaryTests(unittest.TestCase):
    def setUp(self):
        spec = importlib.util.spec_from_file_location(
            "summary", Path(__file__).with_name("summarize-resources.py"))
        self.summary = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.summary)
        self.records = [
            dict(type="metadata", schema=1, duration_seconds=2, interval_seconds=2,
                 commit="test", mode="visible", os="Darwin", os_release="test",
                 architecture="arm64"),
            dict(type="sample", elapsed_seconds=0.01, collection_seconds=0.01,
                 rss_bytes=100, processes=1, threads=None, handles=None,
                 cpu_percent_one_core=None, arrived=None, departed=None),
            dict(type="sample", elapsed_seconds=2.01, collection_seconds=0.02,
                 rss_bytes=120, processes=2, threads=None, handles=None,
                 cpu_percent_one_core=5.0, arrived=1, departed=0),
            dict(type="complete", samples=2),
        ]

    def test_summary(self):
        result = self.summary.summarize(self.records)
        self.assertEqual(result["rss_bytes"], dict(first=100, last=120, peak=120, delta=20))
        self.assertEqual(result["cpu_percent_one_core"], dict(median=5.0, peak=5.0))
        self.assertEqual(result["process_churn"], dict(arrived=1, departed=0))
        self.assertIsNone(result["handles"])
        self.assertEqual(result["assessment"], "observations-only")

    def test_reject_incomplete_or_invalid(self):
        with self.assertRaises(ValueError):
            self.summary.summarize(self.records[:-1])
        self.records[-1]["samples"] = 3
        with self.assertRaises(ValueError):
            self.summary.summarize(self.records)
        self.records[-1]["samples"] = 2
        self.records[2]["cpu_percent_one_core"] = None
        with self.assertRaises(ValueError):
            self.summary.summarize(self.records)
        self.records[2]["cpu_percent_one_core"] = 5
        self.records[2]["elapsed_seconds"] = 1
        with self.assertRaises(ValueError):
            self.summary.summarize(self.records)


if __name__ == "__main__":
    unittest.main()
