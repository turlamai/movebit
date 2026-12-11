"""Offline release-authorization contract tests with real Git history.

The gh stub supplies the post-jq API output. These tests exercise the shell
gate, not GitHub's availability or branch protection configuration.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


GATE = Path(__file__).resolve().with_name("check-release-authorization.sh")
REPO = "turlamai/movebit"

GH_STUB = """#!/usr/bin/env python3
import os
import sys

if len(sys.argv) != 6 or sys.argv[1:3] != ["api", "--paginate"] or sys.argv[4] != "--jq":
    sys.exit(2)
endpoint = sys.argv[3]
if endpoint == f"repos/{os.environ['GH_REPO']}/commits/{os.environ['GITHUB_SHA']}/pulls?per_page=100":
    if os.environ.get("FIXTURE_API_FAIL") == "pulls":
        sys.exit(1)
    print(os.environ["FIXTURE_ROWS"], end="")
elif endpoint == f"repos/{os.environ['GH_REPO']}/pulls/42/files?per_page=100":
    if os.environ.get("FIXTURE_API_FAIL") == "files":
        sys.exit(1)
    print(os.environ["FIXTURE_FILES"], end="")
else:
    sys.exit(2)
"""


class ReleaseAuthorizationTests(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.git("init", "-q")
        self.git("config", "user.email", "fixture@example.invalid")
        self.git("config", "user.name", "Release fixture")
        self.version = self.root / "VERSION"
        self.version.write_text("0.1.3\n")
        self.git("add", "VERSION")
        self.git("commit", "-qm", "previous release")
        self.version.write_text("0.1.4\n")
        self.git("add", "VERSION")
        self.git("commit", "-qm", "release bump")
        self.sha = self.git("rev-parse", "HEAD")
        bin_dir = self.root / "bin"
        bin_dir.mkdir()
        gh = bin_dir / "gh"
        gh.write_text(GH_STUB)
        gh.chmod(0o755)
        self.env = os.environ.copy()
        self.env.update({
            "PATH": str(bin_dir) + os.pathsep + self.env["PATH"],
            "GH_REPO": REPO,
            "GITHUB_SHA": self.sha,
            "FIXTURE_ROWS": self.row(),
            "FIXTURE_FILES": "VERSION\nrivet.rktd\nCHANGELOG.md\n",
            "FIXTURE_API_FAIL": "",
        })

    def git(self, *args):
        return subprocess.check_output(["git", *args], cwd=self.root, text=True).strip()

    def row(self, number="42", sha=None, target="main", branch="release/v0.1.4", repo=REPO):
        return "\t".join((number, sha or self.sha, target, branch, repo)) + "\n"

    def gate(self, **changes):
        return subprocess.run(
            ["bash", str(GATE), "VERSION"], cwd=self.root,
            env={**self.env, **changes}, text=True, capture_output=True,
        )

    def rejects(self, **changes):
        result = self.gate(**changes)
        self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertNotIn("Authorized release PR", result.stdout)

    def test_exact_release_merge(self):
        result = self.gate()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Authorized release PR #42 for v0.1.4", result.stdout)

    def test_unrelated_associated_pr_is_ignored(self):
        result = self.gate(FIXTURE_ROWS=self.row(number="99", branch="feature") + self.row())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_no_merged_pr(self):
        self.rejects(FIXTURE_ROWS="")

    def test_wrong_merge_commit(self):
        self.rejects(FIXTURE_ROWS=self.row(sha="a" * 40))

    def test_wrong_target(self):
        self.rejects(FIXTURE_ROWS=self.row(target="develop"))

    def test_wrong_release_branch(self):
        self.rejects(FIXTURE_ROWS=self.row(branch="release/v0.1.3"))

    def test_fork(self):
        self.rejects(FIXTURE_ROWS=self.row(repo="fork/movebit"))

    def test_ambiguous_matching_pr(self):
        self.rejects(FIXTURE_ROWS=self.row() + self.row(number="43"))

    def test_version_not_in_pr_files(self):
        self.rejects(FIXTURE_FILES="rivet.rktd\nVERSION.old\n")

    def test_no_actual_version_change(self):
        self.git("commit", "--allow-empty", "-qm", "not a version bump")
        sha = self.git("rev-parse", "HEAD")
        self.rejects(GITHUB_SHA=sha, FIXTURE_ROWS=self.row(sha=sha))

    def test_pr_api_failure(self):
        self.rejects(FIXTURE_API_FAIL="pulls")

    def test_file_api_failure(self):
        self.rejects(FIXTURE_API_FAIL="files")

    def test_nonstable_version(self):
        self.version.write_text("0.1.4-rc.1\n")
        self.rejects()


if __name__ == "__main__":
    unittest.main(verbosity=2)
