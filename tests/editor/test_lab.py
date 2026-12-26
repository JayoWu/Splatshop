"""Local experiment lifecycle with real child processes and no GPU or editor."""

import os
from pathlib import Path
import sys
import tempfile
import time
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "python"))
from splatshop.lab import Lab
from splatshop.lab.commands import execute
from splatshop.lab.supervisor import save

PRELUDE = """
import json, os, sys, time
from pathlib import Path
out = Path(os.environ["SPLATSHOP_OUTPUT"])
params = json.loads(Path(os.environ["SPLATSHOP_PARAMS"]).read_text(encoding="utf8"))
assert sys.flags.isolated
assert "OPENAI_API_KEY" not in os.environ
assert "SPLATSHOP_MCP_TOKEN" not in os.environ
"""
ANALYSIS = """
(out/"result.json").write_text(json.dumps({"kind":"analysis","metrics":{"ok":1}}))
"""


class Experiments(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name).resolve()
        self.approvals = []
        self.lab = self.reopen()
        self.data = self.lab.root / "snapshots" / ("a" * 32)
        self.data.mkdir(parents=True)
        save(
            self.data / "manifest.json",
            dict(format="splatshop.rows.v1", stamp="session-1", id=1, count=2, stride=52),
        )
        (self.data / "rows.bin").write_bytes(bytes(104))

    def reopen(self):
        def allow(proposal):
            self.approvals.append(proposal)
            return True

        return Lab(self.root, python=sys.executable, approve=allow)

    def finish(self, job, expected="succeeded"):
        state = self.lab.wait(job, timeout=10)
        self.assertEqual(state["status"], expected, state)
        return state

    def test_approval_and_resume(self):
        source = (
            PRELUDE
            + """
if "SPLATSHOP_CHECKPOINT" not in os.environ:
    (out/"checkpoint.bin").write_bytes(b"epoch-7")
    raise SystemExit(9)
assert Path(os.environ["SPLATSHOP_CHECKPOINT"]).read_bytes()==b"epoch-7"
assert os.environ["SPLATSHOP_MODEL"]=="second"
assert params=={"item":42}
"""
            + ANALYSIS
        )
        denied = Lab(self.root, python=sys.executable)
        with self.assertRaises(PermissionError):
            denied.start(self.data, source)
        self.assertFalse(denied.list())
        with patch.dict(os.environ, OPENAI_API_KEY="fake", SPLATSHOP_MCP_TOKEN="fake"):
            job = self.lab.start(self.data, source, params={"item": 42}, model="first")
            self.assertTrue(self.finish(job, "failed")["checkpoint"])
            with self.assertRaises(PermissionError):
                denied.resume(job)
            self.lab = self.reopen()
            again = self.lab.resume(job, model="second")
            state = self.finish(again)
        self.assertEqual(state["metrics"], {"ok": 1})
        self.assertEqual(state["model"], "second")
        self.assertEqual(self.approvals[-1]["parent"], job)
        self.assertEqual(self.approvals[-1]["code"], source)
        with self.assertRaises(ValueError):
            self.lab.resume(again)
        (self.lab.jobs / job / "run.py").write_text("print(10)")
        with self.assertRaisesRegex(ValueError, "changed"):
            self.lab.resume(job)
        self.assertEqual(len(self.approvals), 2)

    def test_budgets_cancel_and_gpu_lease(self):
        slow = (
            PRELUDE
            + """(out/"progress.json").write_text(json.dumps({"fraction":0.25}))
time.sleep(15)
"""
            + ANALYSIS
        )
        job = self.lab.start(self.data, slow, device="cuda")
        try:
            end = time.monotonic() + 5
            while "progress" not in self.lab.status(job) and time.monotonic() < end:
                time.sleep(0.05)
            self.assertEqual(self.lab.status(job)["progress"], 0.25)
            other = self.lab.start(self.data, PRELUDE + ANALYSIS, device="cuda")
            self.assertIn("busy", self.finish(other, "failed")["error"])
        finally:
            execute(self.reopen(), "cancel", {"job": job})
            self.finish(job, "cancelled")
        self.finish(self.lab.start(self.data, slow, timeout=1, device="cuda"), "timed_out")
        job = self.lab.start(self.data, PRELUDE + ANALYSIS, max_bytes=5)
        self.assertIn("budget", self.finish(job, "failed")["error"])
        job = self.lab.start(self.data, PRELUDE + ANALYSIS.replace('{"ok":1}', '{"ok":"raw user log"}'))
        self.assertIn("metrics", self.finish(job, "failed")["error"])

    def test_portable_skill(self):
        source = PRELUDE + ANALYSIS
        job = self.lab.start(self.data, source, params={"local": "private"})
        self.finish(job)
        self.lab.publish(
            job, "count", "Count rows", defaults={"factor": 3}, instructions="Use a new snapshot."
        )
        package = self.lab.skills.export("count", self.root / "packages")
        self.assertNotIn("private", (package / "lab.json").read_text())
        self.assertIn("Use a new snapshot.", (package / "SKILL.md").read_text())
        self.assertEqual(self.lab.skills.install(package)["version"], 2)
        self.assertEqual(self.reopen().skills.catalog()[0]["version"], 2)
        state = execute(self.lab, "skill", dict(name="count", version=1, snapshot=self.data.name, wait=5))
        self.assertEqual(self.finish(state["id"])["origin"], {"skill": "count", "version": 1})
        self.assertEqual(self.approvals[-1]["params"], {"factor": 3})
        (package / "scripts/run.py").write_text("print(123)")
        with self.assertRaisesRegex(ValueError, "changed"):
            self.lab.skills.install(package)
        with self.assertRaises(ValueError):
            self.lab.skills.load("../count")
        with self.assertRaises(ValueError):
            self.lab.status("..")
        with self.assertRaises(ValueError):
            self.lab.start(self.data, source, environment="../env")

    def test_candidate_integrity(self):
        script = (
            PRELUDE
            + """
(out/"candidate.bin").write_bytes(bytes([1,0]))
(out/"result.json").write_text(json.dumps({"kind":"selection"}))
"""
        )
        job = self.lab.start(self.data, script)
        self.finish(job)
        with self.assertRaises(ValueError):
            self.lab.publish(job, "pending", "Unreviewed")
        (self.lab.jobs / job / "output/candidate.bin").write_bytes(bytes([0, 1]))
        with self.assertRaisesRegex(ValueError, "changed"):
            self.lab.preview(job)
        bad = self.lab.start(self.data, script.replace("[1,0]", "[1]"))
        self.assertIn("wrong size", self.finish(bad, "failed")["error"])
        (self.data / "rows.bin").write_bytes(b"")
        with self.assertRaisesRegex(ValueError, "Truncated"):
            self.lab.start(self.data, script)


if __name__ == "__main__":
    unittest.main()
