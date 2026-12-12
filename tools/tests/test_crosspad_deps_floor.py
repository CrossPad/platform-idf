"""main/include/crosspad_deps.h: same MAJOR and at least the declared triple, or #error."""
import re, shutil, subprocess
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
CXX = shutil.which("g++") or shutil.which("c++")


def floor(which):
    """The floor main/include/crosspad_deps.h declares, so the test follows it when it is raised."""
    text = (ROOT / "main" / "include" / "crosspad_deps.h").read_text()
    return tuple(int(re.search(rf"CROSSPAD_IDF_REQUIRES_{which}_{p}\s+(\d+)", text).group(1))
                 for p in ("MAJOR", "MINOR", "PATCH"))


CORE, GUI = floor("CORE"), floor("GUI")


def bump(v, minor=0, patch=0):
    return (v[0], v[1] + minor, v[2] + patch)


def compile_with(tmp_path, core, gui):
    for sub, name, prefix, v in (("crosspad", "CrosspadCoreVersion.hpp", "CROSSPAD_CORE_VERSION", core),
                                 ("crosspad-gui", "CrosspadGuiVersion.hpp", "CROSSPAD_GUI_VERSION", gui)):
        d = tmp_path / sub
        d.mkdir(exist_ok=True)
        (d / name).write_text("#pragma once\n" + "".join(
            f"#define {prefix}_{p} {x}\n" for p, x in zip(("MAJOR", "MINOR", "PATCH"), v)))
    src = tmp_path / "t.cpp"
    src.write_text('#include "crosspad_deps.h"\n')
    return subprocess.run([CXX, "-fsyntax-only", "-Werror=cpp", "-I", str(ROOT / "main" / "include"),
                           "-I", str(tmp_path), str(src)], capture_output=True, text=True)


pytestmark = pytest.mark.skipif(CXX is None, reason="no C++ compiler on this host")


@pytest.mark.parametrize("core,gui", [(CORE, GUI), (bump(CORE, minor=7), GUI),
                                      (bump(CORE, patch=1), bump(GUI, minor=3))])
def test_at_or_above_the_floor_builds_without_a_warning(tmp_path, core, gui):
    r = compile_with(tmp_path, core, gui)
    assert r.returncode == 0, r.stderr


@pytest.mark.parametrize("core,gui,what", [((CORE[0] - 1, 99, 9), GUI, "crosspad-core"),
                                           ((CORE[0] + 1, 0, 0), GUI, "crosspad-core"),
                                           (CORE, (GUI[0] - 1, 99, 9), "crosspad-gui"),
                                           (CORE, (GUI[0] + 1, 0, 0), "crosspad-gui")])
def test_below_the_floor_or_another_major_is_an_error(tmp_path, core, gui, what):
    r = compile_with(tmp_path, core, gui)
    assert r.returncode != 0 and what in r.stderr


@pytest.mark.parametrize("core,gui,what", [((CORE[0], CORE[1] - 1, 99), GUI, "crosspad-core"),
                                           (CORE, (GUI[0], GUI[1] - 1, 99), "crosspad-gui")])
def test_a_lower_minor_is_below_the_floor_whatever_its_patch(tmp_path, core, gui, what):
    r = compile_with(tmp_path, core, gui)
    assert r.returncode != 0 and what in r.stderr
