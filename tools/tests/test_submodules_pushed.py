import io
import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import submodules_pushed as sp

ZERO = "0" * 40


def git(cwd, *args):
    return subprocess.run(["git", "-c", "protocol.file.allow=always", *args], cwd=cwd, check=True,
                          capture_output=True, text=True).stdout.strip()


def commit(repo, name):
    (repo / name).write_text(name)
    git(repo, "add", name)
    git(repo, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", name)
    return git(repo, "rev-parse", "HEAD")


@pytest.fixture
def world(tmp_path, monkeypatch):
    """A submodule "server" (bare), a clone of it with one pushed and one local-only commit, and a superproject
    whose gitlink can point at either."""
    monkeypatch.setenv("GIT_CONFIG_COUNT", "1")
    monkeypatch.setenv("GIT_CONFIG_KEY_0", "protocol.file.allow")
    monkeypatch.setenv("GIT_CONFIG_VALUE_0", "always")
    monkeypatch.delenv("GITHUB_ACTIONS", raising=False)
    monkeypatch.setattr(sp, "ALLOWED_PROTOCOLS", sp.ALLOWED_PROTOCOLS + ("file",))   # the fake server is a path
    server = tmp_path / "core.git"
    git(tmp_path, "init", "-q", "--bare", "-b", "main", str(server))
    work = tmp_path / "core"
    git(tmp_path, "clone", "-q", str(server), str(work))
    pushed = commit(work, "a")
    git(work, "push", "-q", "origin", "HEAD:main")
    local = commit(work, "b")                                   # never pushed
    sup = tmp_path / "sup"
    sup.mkdir()
    git(sup, "init", "-q", "-b", "main")
    git(sup, "submodule", "add", "-q", str(server), "components/core")
    git(sup / "components/core", "checkout", "-q", pushed)
    git(sup, "add", "components/core")
    git(sup, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "sup")
    monkeypatch.chdir(sup)
    return {"sup": sup, "pushed": pushed, "local": local, "work": work}


def point_at(world, sha):
    sub = world["sup"] / "components/core"
    git(sub, "fetch", "-q", str(world["work"]), sha)
    git(sub, "checkout", "-q", sha)
    git(world["sup"], "add", "components/core")
    git(world["sup"], "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "move")
    return git(world["sup"], "rev-parse", "HEAD")


def test_check_passes_when_every_gitlink_is_on_the_server(world):
    assert sp.main(["check", "--recursive"]) == 0


def test_check_names_the_submodule_the_commit_and_the_fix(world, capsys, monkeypatch, tmp_path):
    point_at(world, world["local"])
    summary = tmp_path / "summary.md"
    monkeypatch.setenv("GITHUB_ACTIONS", "true")
    monkeypatch.setenv("GITHUB_STEP_SUMMARY", str(summary))
    assert sp.main(["check"]) == 1
    err = capsys.readouterr().err
    assert err.startswith("::error file=.gitmodules,title=Submodule commit not on GitHub::components/core points at "
                          + world["local"][:12])
    assert f"git -C components/core push origin {world['local']}:refs/heads/<branch>" in err
    assert world["local"][:12] in summary.read_text()


def test_check_says_when_the_server_cannot_be_asked(world, capsys):
    git(world["sup"], "config", "-f", ".gitmodules", "submodule.components/core.url", "/nonexistent/core.git")
    git(world["sup"], "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qam", "bad url")
    assert sp.main(["check"]) == 2
    assert "could not ask GitHub" in capsys.readouterr().err


def push_lines(monkeypatch, *lines):
    monkeypatch.setattr(sys, "stdin", io.StringIO("".join(f"{l}\n" for l in lines)))


def test_pre_push_refuses_a_gitlink_to_a_local_only_commit(world, monkeypatch, capsys):
    base = git(world["sup"], "rev-parse", "HEAD")
    tip = point_at(world, world["local"])
    push_lines(monkeypatch, f"refs/heads/x {tip} refs/heads/x {base}")
    assert sp.main(["pre-push", "origin", "url"]) == 1
    err = capsys.readouterr().err
    assert "Push refused" in err and "components/core" in err and "--no-verify" in err


def test_pre_push_lets_a_pushed_commit_through(world, monkeypatch):
    base = git(world["sup"], "rev-parse", "HEAD")
    git(world["work"], "push", "-q", "origin", "HEAD:feature")
    tip = point_at(world, world["local"])
    push_lines(monkeypatch, f"refs/heads/x {tip} refs/heads/x {base}")
    assert sp.main(["pre-push", "origin", "url"]) == 0


def test_pre_push_asks_nothing_when_no_gitlink_changed(world, monkeypatch):
    base = git(world["sup"], "rev-parse", "HEAD")
    tip = commit(world["sup"], "readme")
    monkeypatch.setattr(sp, "on_server", lambda *a: pytest.fail("asked the server"))
    push_lines(monkeypatch, f"refs/heads/x {tip} refs/heads/x {base}")
    assert sp.main(["pre-push", "origin", "url"]) == 0


def test_pre_push_of_a_new_branch_compares_with_the_default_branch(world, monkeypatch):
    git(world["sup"], "update-ref", "refs/remotes/origin/main", "HEAD")
    tip = point_at(world, world["local"])
    push_lines(monkeypatch, f"refs/heads/x {tip} refs/heads/x {ZERO}")
    assert sp.main(["pre-push", "origin", "url"]) == 1


def test_pre_push_ignores_a_delete(world, monkeypatch):
    push_lines(monkeypatch, f"(delete) {ZERO} refs/heads/x {world['pushed']}")
    assert sp.main(["pre-push", "origin", "url"]) == 0


@pytest.mark.parametrize("url", ["--upload-pack=touch /tmp/pwned", "ext::sh -c touch% /tmp/pwned", "file:///etc"])
def test_a_url_from_gitmodules_cannot_run_anything(world, monkeypatch, url):
    monkeypatch.setattr(sp, "ALLOWED_PROTOCOLS", ("https", "ssh"))
    answer = sp.on_server(url, world["pushed"], [])
    assert answer is not True and answer is not False                 # refused, never "on the server"
    assert not Path("/tmp/pwned").exists()


@pytest.mark.skipif(shutil.which("sh") is None, reason="no sh on PATH")
def test_the_hook_passes_over_a_python3_that_does_not_run(tmp_path):
    # Windows without Python 3 from the Store: `python3` is a placeholder that only prints and fails.
    for name, body in (("python3", "echo 'Python was not found' >&2; exit 49"),
                       ("python", '[ "$1" = "-c" ] || echo "checked with python"')):
        (tmp_path / name).write_bytes(f"#!/bin/sh\n{body}\n".encode())
        (tmp_path / name).chmod(0o755)
    hook = Path(__file__).resolve().parents[1] / "githooks" / "pre-push"
    r = subprocess.run([shutil.which("sh"), str(hook), "origin", "url"], stdin=subprocess.DEVNULL,
                       env={**os.environ, "PATH": f"{tmp_path}{os.pathsep}{os.environ['PATH']}"},
                       capture_output=True, text=True)
    assert r.returncode == 0 and "checked with python" in r.stdout
