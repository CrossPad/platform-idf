#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Is every submodule commit this repository points at on GitHub?

A commit whose gitlink names a submodule commit that was never pushed builds
on the machine that made it and nowhere else: CI's checkout dies with
"upload-pack: not our ref <sha>" before anything compiles (platform-idf#57,
2026-12-02, a crosspad-core commit left on a laptop). This asks GitHub the
same question the checkout will, by fetching exactly that commit into an
empty scratch repository, and names the submodule, the commit and the push
that fixes it.

  submodules_pushed.py check [--recursive]   CI: every gitlink of HEAD (and,
                                             with --recursive, of every
                                             checked-out submodule)
  submodules_pushed.py pre-push <remote> <url>   the git hook: the gitlinks a
                                             push changes (refs on stdin)

Exit 0 all there, 1 something is missing, 2 GitHub could not be asked.
"""

import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ZERO = "0" * 40
# What git says when the server has no such commit (or none reachable from a ref).
MISSING = ("not our ref", "couldn't find remote ref", "no such remote ref", "did not contain",
           "unadvertised object")
# The url comes from .gitmodules, which a pull request (a fork's too) writes: only these transports may run,
# never ext:: (a command) or file:: (the runner's disk). ssh for a clone that rewrites github.com with insteadOf.
ALLOWED_PROTOCOLS = ("https", "ssh")
SHA = re.compile(r"[0-9a-f]{40}|[0-9a-f]{64}")


def protocol_args():
    args = ["-c", "protocol.allow=never"]
    for proto in ALLOWED_PROTOCOLS:
        args += ["-c", f"protocol.{proto}.allow=always"]
    return args


def git(*args, cwd=None, check=True):
    p = subprocess.run(["git", *args], cwd=cwd, capture_output=True, text=True)
    if check and p.returncode:
        raise RuntimeError(f"git {' '.join(args)}: {p.stderr.strip()}")
    return p


def gitlinks(repo, rev="HEAD"):
    """{path: sha} of every submodule gitlink in `rev`'s tree."""
    out = git("ls-tree", "-r", "-z", rev, cwd=repo).stdout
    links = {}
    for entry in filter(None, out.split("\0")):
        meta, path = entry.split("\t", 1)
        mode, kind, sha = meta.split()
        if kind == "commit":
            links[path] = sha
    return links


def submodule_urls(repo, rev="HEAD"):
    """{path: url} from `rev`'s .gitmodules (empty when it has none)."""
    p = git("config", "--blob", f"{rev}:.gitmodules", "--get-regexp", r"^submodule\..*\.(path|url)$",
            cwd=repo, check=False)
    names = {}
    for line in p.stdout.splitlines():
        key, value = line.split(" ", 1)
        name, field = key[len("submodule."):].rsplit(".", 1)
        names.setdefault(name, {})[field] = value
    return {v["path"]: v["url"] for v in names.values() if "path" in v and "url" in v}


def auth_args(repo):
    """The superproject's own http.<url>.extraheader settings (actions/checkout's token lives there), passed on
    to the scratch fetch; on a developer's machine there are none and the credential helper answers."""
    p = git("config", "--get-regexp", r"^http\..*\.extraheader$", cwd=repo, check=False)
    args = []
    for line in p.stdout.splitlines():
        key, value = line.split(" ", 1)
        args += ["-c", f"{key}={value}"]
    return args


def on_server(url, sha, auth):
    """True: the server serves `sha`; False: it does not; str: it could not be asked (the error)."""
    if url.startswith("-") or not SHA.fullmatch(sha):
        return f"refused to fetch {url!r} {sha!r}: not a url and a commit id"
    with tempfile.TemporaryDirectory(prefix="submodule-check-") as scratch:
        git("init", "-q", "--bare", scratch)
        p = subprocess.run(["git", *auth, *protocol_args(), "-C", scratch, "fetch", "-q", "--no-tags",
                            "--depth=1", "--filter=tree:0", "--", url, sha],
                           capture_output=True, text=True, env={**os.environ, "GIT_TERMINAL_PROMPT": "0"})
    if p.returncode == 0:
        return True
    err = p.stderr.strip()
    return False if any(m in err.lower() for m in MISSING) else (err or f"git fetch exit {p.returncode}")


def fix_hint(path, sha):
    return (f"Push it from the clone that has it: git -C {path} push origin {sha}:refs/heads/<branch>  "
            f"(or point {path} back at a commit that is on GitHub)")


def report(problems, unknown, ci):
    for path, sha, url in problems:
        msg = f"{path} points at {sha[:12]}, which is not on {url}. {fix_hint(path, sha)}"
        print(f"::error file=.gitmodules,title=Submodule commit not on GitHub::{msg}" if ci
              else f"  ✗ {msg}", file=sys.stderr)
    for path, sha, err in unknown:
        msg = f"{path} @ {sha[:12]}: could not ask GitHub: {err}"
        print(f"::error title=Submodule check could not reach GitHub::{msg}" if ci else f"  ? {msg}",
              file=sys.stderr)
    summary = os.environ.get("GITHUB_STEP_SUMMARY")
    if ci and summary and problems:
        with open(summary, "a") as f:
            f.write("## Submodule commits missing on GitHub\n\nThe checkout cannot fetch these, so nothing was "
                    "built. Push each commit to its repository (or point the submodule back), then re-run.\n\n"
                    "| Submodule | Commit | Fix |\n|---|---|---|\n")
            for path, sha, url in problems:
                f.write(f"| `{path}` | `{sha[:12]}` | `git -C {path} push origin {sha}:refs/heads/<branch>` |\n")


def check_links(repo, links, urls, auth, prefix=""):
    problems, unknown = [], []
    for path, sha in sorted(links.items()):
        url = urls.get(path)
        if not url:
            unknown.append((prefix + path, sha, "no url for it in .gitmodules"))
            continue
        answer = on_server(url, sha, auth)
        if answer is False:
            problems.append((prefix + path, sha, url))
        elif answer is not True:
            unknown.append((prefix + path, sha, answer))
        else:
            print(f"  ok {prefix}{path} @ {sha[:12]}")
    return problems, unknown


def cmd_check(recursive):
    repo = Path(git("rev-parse", "--show-toplevel").stdout.strip())
    auth = auth_args(repo)
    todo, problems, unknown = [(repo, "")], [], []
    while todo:
        here, prefix = todo.pop(0)
        links = gitlinks(here)
        p, u = check_links(here, links, submodule_urls(here), auth, prefix)
        problems += p
        unknown += u
        if recursive:                     # nested gitlinks, of the submodules already checked out
            todo += [(here / path, f"{prefix}{path}/") for path in links if (here / path / ".git").exists()]
    report(problems, unknown, ci=bool(os.environ.get("GITHUB_ACTIONS")))
    return 1 if problems else 2 if unknown else 0


def cmd_pre_push(remote):
    """The gitlinks each pushed tip changes against what the remote already has (that branch, else its
    default branch): only those can be new to GitHub. Refs come on stdin, one push line each."""
    repo = Path(git("rev-parse", "--show-toplevel").stdout.strip())
    head = git("symbolic-ref", "-q", f"refs/remotes/{remote}/HEAD", cwd=repo, check=False).stdout.strip()
    default = head or f"refs/remotes/{remote}/main"
    changed = {}
    for line in sys.stdin:
        parts = line.split()
        if len(parts) != 4 or parts[1] == ZERO:          # a delete pushes no commit
            continue
        local_sha, remote_sha = parts[1], parts[3]
        base = remote_sha if remote_sha != ZERO and git("cat-file", "-e", remote_sha, cwd=repo,
                                                         check=False).returncode == 0 else default
        old = gitlinks(repo, base) if git("rev-parse", "-q", "--verify", base, cwd=repo,
                                          check=False).returncode == 0 else {}
        urls = submodule_urls(repo, local_sha)
        for path, sha in gitlinks(repo, local_sha).items():
            if old.get(path) != sha:
                changed[(path, sha)] = urls.get(path)
    if not changed:
        return 0
    print(f"Checking {len(changed)} submodule commit(s) this push points at...", flush=True)
    problems, unknown = check_links(repo, {p: s for p, s in changed}, {p: u for (p, _), u in changed.items() if u},
                                    auth_args(repo))
    if not problems and not unknown:
        return 0
    print("\nPush refused: CI could not check these out.", file=sys.stderr)
    report(problems, unknown, ci=False)
    print("\nPush the submodule commit first, then push this again. Sure it is fine? git push --no-verify",
          file=sys.stderr)
    return 1


def main(argv):
    if argv[:1] == ["check"]:
        return cmd_check("--recursive" in argv[1:])
    if argv[:1] == ["pre-push"] and len(argv) >= 2:
        return cmd_pre_push(argv[1])
    print(__doc__, file=sys.stderr)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
