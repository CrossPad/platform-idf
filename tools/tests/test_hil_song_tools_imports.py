"""The song tools share hil_perf_song.py's helpers by name, and only a board
runs them: a helper renamed or removed there must fail here."""
import ast
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
TREES = {p.stem: ast.parse(p.read_text(encoding="utf-8")) for p in sorted(TOOLS.glob("hil_*.py"))}


def names(tree: ast.Module) -> set[str]:
    """What another module can import from it."""
    out: set[str] = set()
    for node in tree.body:
        if isinstance(node, (ast.FunctionDef, ast.ClassDef)):
            out.add(node.name)
        elif isinstance(node, (ast.Import, ast.ImportFrom)):
            out |= {a.asname or a.name for a in node.names}
        elif isinstance(node, (ast.Assign, ast.AnnAssign)):
            targets = node.targets if isinstance(node, ast.Assign) else [node.target]
            out |= {n.id for t in targets for n in ast.walk(t) if isinstance(n, ast.Name)}
    return out


@pytest.mark.parametrize("tool", TREES)
def test_every_name_taken_from_another_song_tool_is_there(tool):
    for node in ast.walk(TREES[tool]):
        if isinstance(node, ast.ImportFrom) and node.module in TREES:
            assert {a.name for a in node.names} <= names(TREES[node.module])
