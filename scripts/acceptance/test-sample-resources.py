"""Portable unit tests for resource evidence calculations (no desktop needed)."""
import importlib.util
from pathlib import Path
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


if __name__ == "__main__":
    unittest.main()
