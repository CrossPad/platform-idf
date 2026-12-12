"""main.yml's host-tests job: both host suites, in the build's image, skipped for docs-only pull requests."""
from pathlib import Path

import yaml

DOC = yaml.safe_load((Path(__file__).resolve().parents[2] / ".github" / "workflows" / "main.yml").read_text())
JOB = DOC["jobs"]["host-tests"]


def test_runs_where_the_build_does_and_is_skipped_for_docs_only_changes():
    assert JOB["needs"] == "changes"
    assert JOB["if"] == "needs.changes.outputs.code == 'true'"
    assert JOB["runs-on"] == DOC["jobs"]["matrix"]["runs-on"]


def test_uses_the_pinned_build_image_with_least_privilege():
    assert JOB["container"] == DOC["jobs"]["matrix"]["container"]
    assert JOB["permissions"] == {"packages": "read", "contents": "read"}


def test_runs_both_suites():
    runs = "\n".join(s["run"] for s in JOB["steps"] if "run" in s)
    assert "pytest" in runs and "tools/tests" in runs
    assert "main/tests" in runs and "ctest" in runs


def test_checks_out_only_the_submodules_the_suites_read():
    runs = [s["run"] for s in JOB["steps"] if "git submodule update" in s.get("run", "")]
    assert len(runs) == 1 and runs[0].endswith("components/crosspad-core components/crosspad-gui")
    assert not any(s.get("with", {}).get("submodules") for s in JOB["steps"])
