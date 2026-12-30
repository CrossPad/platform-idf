"""The release-smoke job in main.yml: its shape is pinned, and its run script is
executed with bash against a fake crosspad-hil (bench claim / run / release) and
a fake curl. Red must mean "not checked on hardware" as well as "failed"."""
import json
import subprocess
import sys
from pathlib import Path

import pytest
import yaml

WORKFLOW = Path(__file__).resolve().parents[2] / ".github" / "workflows" / "main.yml"
TAG = "v1.2.3-rc4"
CLAIM = "bench claim --ttl 75 release_check v1.2.3-rc4 (check)"
RUN = "run release_check --tag v1.2.3-rc4 --catalog-timeout 120"
RELEASE = "bench release unchanged by release_check v1.2.3-rc4"


def job():
    return yaml.safe_load(WORKFLOW.read_text())["jobs"]["release-smoke"]


def step():
    return job()["steps"][0]


def alert_step():
    return job()["steps"][1]


def test_job_shape():
    j = job()
    assert j["needs"] == ["catalog-check"]
    # not always(): a cancelled run must not start driving the board
    assert j["if"] == "${{ !cancelled() && needs.catalog-check.result == 'success' && vars.RELEASE_SMOKE != '' }}"
    assert j["concurrency"] == {"group": "crosspad-bench", "cancel-in-progress": False}
    assert j["runs-on"] == ["self-hosted", "crosspad-bench"]
    assert j["permissions"] == {"contents": "read"}
    # 30 min waiting for the bench + release_check's own budget
    assert j["timeout-minutes"] == 75
    assert [s["name"] for s in j["steps"]] == ["release_check", "alert"]
    assert not any("uses" in s for s in j["steps"])  # no checkout


def test_step_env_and_no_expression_in_run():
    s = step()
    assert s["env"]["GH_TOKEN"] == "${{ github.token }}"
    assert s["env"]["MODE"] == "${{ vars.RELEASE_SMOKE }}"
    assert s["env"]["CROSSPAD_HIL_BIN"] == "${{ vars.CROSSPAD_HIL_BIN }}"
    assert s["env"]["CROSSPAD_HIL_SHARED_DIR"] == "${{ vars.CROSSPAD_HIL_SHARED_DIR }}"
    assert "${{" not in s["run"]
    # the step that runs the (host-installed) binary never holds the webhook
    assert "DISCORD_CI_ALERTS_WEBHOOK" not in s["env"] and "DISCORD" not in s["run"]
    assert "if" not in s


def test_alert_step_alone_holds_the_webhook_and_runs_on_failure():
    a = alert_step()
    assert a["if"] == "${{ failure() }}"
    assert a["env"] == {"DISCORD_CI_ALERTS_WEBHOOK": "${{ secrets.DISCORD_CI_ALERTS_WEBHOOK }}"}
    assert "${{" not in a["run"]
    assert "crosspad-hil" not in a["run"] and "CROSSPAD_HIL_BIN" not in a["run"]
    secrets = [s["name"] for s in job()["steps"] if "secrets." in json.dumps(s)]
    assert secrets == ["alert"]


def test_job_comment_states_trust_model_and_red_meaning():
    text = WORKFLOW.read_text()
    comment = text[:text.index("  release-smoke:\n")].rsplit("\n\n", 1)[1]
    assert "pinned crosspad-hil" in comment and "CROSSPAD_HIL_BIN" in comment
    assert "not checked on hardware" in comment
    assert "CROSSPAD_HIL_SHARED_DIR" in comment


@pytest.fixture
def bench(tmp_path):
    """Run the step's script. `claims` is the exit code of each successive
    `bench claim` (the last repeats). Returns (process, hil calls, curl payload)."""
    if sys.platform == "win32":
        pytest.skip("the step runs on a Linux runner")
    def run(claims=(0,), run_rc=0, mode="check", webhook="https://example.invalid/hook",
            tag=TAG, hil_bin=None, shared="/srv/crosspad-bench"):
        bindir = tmp_path / "bin"
        bindir.mkdir(exist_ok=True)
        calls, payload = tmp_path / "hil.calls", tmp_path / "curl.payload"
        counter = tmp_path / "claims.n"
        for f in (calls, payload, counter):
            f.unlink(missing_ok=True)
        seq = " ".join(str(c) for c in claims)
        hil = tmp_path / "hil"
        hil.write_text(f"""#!/bin/bash
echo "$*" >> {calls}
echo "holder=$CROSSPAD_BENCH_HOLDER shared=$CROSSPAD_HIL_SHARED_DIR" > {calls}.env
case "$1 $2" in
  "bench claim")
    n=$(cat {counter} 2>/dev/null || echo 0); echo $((n + 1)) > {counter}
    codes=({seq}); i=$n; [ "$i" -ge ${{#codes[@]}} ] && i=$((${{#codes[@]}} - 1))
    exit ${{codes[$i]}} ;;
  "run release_check") exit {run_rc} ;;
esac
exit 0
""")
        curl = bindir / "curl"
        curl.write_text(f'#!/bin/sh\necho "$@" > {payload}.args\ncat > {payload}\n')
        hil.chmod(0o755)
        curl.chmod(0o755)
        env = {"PATH": f"{bindir}:/usr/bin:/bin", "HOME": str(tmp_path), "MODE": mode,
               "CROSSPAD_HIL_BIN": str(hil) if hil_bin is None else hil_bin,
               "CROSSPAD_HIL_SHARED_DIR": shared,
               "BENCH_WAIT_S": "2", "BENCH_POLL_S": "1",
               "DISCORD_CI_ALERTS_WEBHOOK": webhook,
               "GITHUB_REF_NAME": tag, "GITHUB_SERVER_URL": "https://github.com",
               "GITHUB_REPOSITORY": "CrossPad/platform-idf", "GITHUB_RUN_ID": "42"}
        # GitHub runs `bash -eo pipefail`; do the same. The alert step runs when the first failed
        # (failure()) and sees only its own env.
        r = subprocess.run(["bash", "-eo", "pipefail", "-c", step()["run"]],
                           env={k: v for k, v in env.items() if k != "DISCORD_CI_ALERTS_WEBHOOK"},
                           capture_output=True, text=True)
        if r.returncode != 0:
            a_env = {k: v for k, v in env.items()
                     if k in ("PATH", "HOME", "GITHUB_REF_NAME", "GITHUB_SERVER_URL",
                              "GITHUB_REPOSITORY", "GITHUB_RUN_ID", "DISCORD_CI_ALERTS_WEBHOOK")}
            subprocess.run(["bash", "-eo", "pipefail", "-c", alert_step()["run"]], env=a_env,
                           capture_output=True, text=True)
        return (r, calls.read_text().splitlines() if calls.exists() else [],
                payload.read_text() if payload.exists() else None)
    return run


def test_claims_runs_and_releases(bench, tmp_path):
    r, calls, payload = bench()
    assert r.returncode == 0 and payload is None
    assert calls == [CLAIM, RUN, RELEASE]
    env = (tmp_path / "hil.calls.env").read_text()
    assert "holder=ci:CrossPad/platform-idf#42" in env
    assert "shared=/srv/crosspad-bench" in env


def test_full_mode_installs_and_says_what_it_left(bench):
    _, calls, _ = bench(mode="full")
    assert calls[1] == RUN + " --install"
    assert calls[2] == ("bench release start slot; v1.2.3-rc4 installed in the other slot "
                        "by release_check")


def test_a_busy_bench_is_waited_for(bench):
    r, calls, _ = bench(claims=(1, 0))
    assert r.returncode == 0
    assert calls.count(CLAIM) == 2
    assert calls[-2:] == [RUN, RELEASE]


def test_a_bench_busy_too_long_is_red_and_untouched(bench):
    r, calls, payload = bench(claims=(1,))
    assert r.returncode == 1
    assert "release NOT checked on hardware: the bench stayed busy" in r.stdout
    assert RUN not in calls and not any(c.startswith("bench release") for c in calls)
    assert payload is not None


def test_a_claim_error_is_red(bench):
    r, calls, _ = bench(claims=(2,))
    assert r.returncode == 1
    assert "bench claim failed (exit 2)" in r.stdout
    assert calls == [CLAIM]


def test_exit_2_is_red_not_checked_and_still_releases(bench):
    r, calls, payload = bench(run_rc=2)
    assert r.returncode == 1 and payload is not None
    assert "release NOT checked on hardware: the bench was not ready" in r.stdout
    assert calls[-1] == RELEASE


def test_failure_alerts_releases_and_fails(bench):
    r, calls, payload = bench(run_rc=1)
    assert r.returncode == 1
    assert calls[-1] == RELEASE
    body = json.loads(payload)
    assert body["content"] == ("**release_check failed or did not run: v1.2.3-rc4**\n"
                               "https://github.com/CrossPad/platform-idf/actions/runs/42")
    assert body["allowed_mentions"] == {"parse": []}


def test_alert_json_survives_a_hostile_tag(bench):
    _, _, payload = bench(run_rc=1, tag='x"}, "a":"b')
    assert json.loads(payload)["content"].startswith(
        '**release_check failed or did not run: x"}, "a":"b**')


def test_failure_without_webhook_still_fails(bench):
    r, _, payload = bench(run_rc=1, webhook="")
    assert r.returncode == 1 and payload is None


@pytest.mark.parametrize("hil_bin", ["", "/nonexistent/crosspad-hil"])
def test_a_missing_hil_is_red_not_a_warning(bench, hil_bin):
    r, calls, _ = bench(hil_bin=hil_bin)
    assert r.returncode == 1 and calls == []
    assert "release NOT checked on hardware: CROSSPAD_HIL_BIN" in r.stdout


def test_no_shared_dir_is_red(bench):
    r, calls, _ = bench(shared="")
    assert r.returncode == 1 and calls == []
    assert "CROSSPAD_HIL_SHARED_DIR is not set" in r.stdout
