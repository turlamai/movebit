"""Guard the restricted native SVG path dialect against malformed artwork."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SWIFT = ROOT / "macos-host/Sources/RivetHost/Companion.swift"
WINDOWS = ROOT / "windows/Mubi.h"
TOKEN = re.compile(r"[MLCZ]|-?(?:\d+(?:\.\d*)?|\.\d+)")
ARITY = {"M": 2, "L": 2, "C": 6, "Z": 0}


def validate(path):
    tokens = TOKEN.findall(path)
    if re.sub(r"[\s,]", "", path) != "".join(tokens):
        raise ValueError("Unsupported path token")
    if not tokens or tokens[0] != "M":
        raise ValueError("Path must begin with M")
    i = 0
    while i < len(tokens):
        command = tokens[i]
        if command not in ARITY:
            raise ValueError("Expected explicit command")
        count = ARITY[command]
        args = tokens[i + 1:i + 1 + count]
        if len(args) != count or any(arg in ARITY for arg in args):
            raise ValueError("Invalid coordinate count")
        i += count + 1


class CompanionArtTests(unittest.TestCase):
    def test_native_paths(self):
        source = SWIFT.read_text(encoding="utf-8")
        paths = re.findall(r'static let (\w+) = "(M [^"]+)"', source)
        self.assertGreaterEqual(len(paths), 15)
        for name, path in paths:
            with self.subTest(name=name):
                validate(path)

    def test_windows_paths(self):
        source = WINDOWS.read_text(encoding="utf-8")
        # C++ permits adjacent string literals in a single path argument.
        calls = re.findall(r'parse_path\s*\(\s*((?:"[^"]*"\s*)+),', source)
        self.assertGreaterEqual(len(calls), 10)
        for literals in calls:
            path = "".join(re.findall(r'"([^"]*)"', literals))
            with self.subTest(path=path):
                validate(path)

    def test_reject_unsupported_commands(self):
        for path in ("M 1 2 h 4", "M 1 2 Q 3 4 5 6", "M 1 2 L 3",
                     "M 1 2 C 3 4 5 6 7 Z", "L 1 2"):
            with self.subTest(path=path), self.assertRaises(ValueError):
                validate(path)

    def test_valid_commands(self):
        validate("M 1 2 L 3 4 C 1 2, 3 4, 5 6 Z")


if __name__ == "__main__":
    unittest.main()
