"""tools/sdkconfig_drift.py: sdkconfig.defaults against the revisions' checked-in sdkconfig.v*."""
import json
import sys
from pathlib import Path

import pytest
import yaml

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import sdkconfig_drift as sd

REPO = Path(__file__).resolve().parents[2]

V2 = """CONFIG_IDF_TARGET="esp32s3"
CONFIG_BSP_BOARD_REV_V2=y
# CONFIG_LV_USE_CLIB_MALLOC is not set
CONFIG_LV_USE_CUSTOM_MALLOC=y
CONFIG_LV_LOG_LEVEL=2
# CONFIG_ESP_TASK_WDT_PANIC is not set
CONFIG_TINYUSB_DESC_BCD_DEVICE=0x0100
CONFIG_TINYUSB_DESC_PRODUCT_STRING="Crosspad"
"""


def project(tmp_path, defaults, v2=V2, **more):
    (tmp_path / "sdkconfig.defaults").write_text(defaults)
    (tmp_path / "sdkconfig.v2").write_text(v2)
    for name, text in more.items():
        (tmp_path / name.replace("__", ".")).write_text(text)
    return tmp_path


def allow_file(tmp_path, *entries):
    (tmp_path / "config").mkdir(exist_ok=True)
    p = tmp_path / "config" / "sdkconfig_drift_allow.json"
    p.write_text(json.dumps({"allow": list(entries)}))
    return p


def keys(diffs):
    return [(d["rev"], d["key"], d["defaults"], d["sdkconfig"]) for d in diffs]


def test_the_four_keys_of_the_audit_are_found(tmp_path):
    root = project(tmp_path, "# LVGL\nCONFIG_LV_USE_CLIB_MALLOC=y\nCONFIG_LV_LOG_LEVEL=3\n"
                             "CONFIG_ESP_SYSTEM_HW_STACK_GUARD=y\nCONFIG_ESP_TASK_WDT_PANIC=y\n")
    assert keys(sd.differences(root)) == [
        ("v2", "CONFIG_LV_USE_CLIB_MALLOC", "y", "not set"),
        ("v2", "CONFIG_LV_LOG_LEVEL", "3", "2"),
        ("v2", "CONFIG_ESP_SYSTEM_HW_STACK_GUARD", "y", "absent"),
        ("v2", "CONFIG_ESP_TASK_WDT_PANIC", "y", "not set"),
    ]


def test_a_difference_names_the_line_in_the_defaults_file(tmp_path, capsys):
    root = project(tmp_path, "# LVGL\nCONFIG_LV_LOG_LEVEL=3\nCONFIG_ESP_SYSTEM_HW_STACK_GUARD=y\n")
    assert sd.main(["--root", str(root)]) == 1
    out = capsys.readouterr().out
    assert "DIFFERS  sdkconfig.v2: CONFIG_LV_LOG_LEVEL is 2, sdkconfig.defaults:2 says 3" in out
    assert "DIFFERS  sdkconfig.v2: CONFIG_ESP_SYSTEM_HW_STACK_GUARD is not in the file, sdkconfig.defaults:3 says y" in out
    assert "2 key(s)" in out


def test_same_values_agree_whatever_their_spelling(tmp_path):
    root = project(tmp_path, "CONFIG_LV_USE_CUSTOM_MALLOC=y\nCONFIG_LV_USE_CLIB_MALLOC=n\n"
                             "# CONFIG_ESP_TASK_WDT_PANIC is not set\nCONFIG_TINYUSB_DESC_BCD_DEVICE=0X0100\n"
                             'CONFIG_TINYUSB_DESC_PRODUCT_STRING="Crosspad"\n')
    assert sd.differences(root) == []
    assert sd.main(["--root", str(root)]) == 0


def test_not_set_agrees_with_an_option_the_revision_does_not_have(tmp_path):
    root = project(tmp_path, "# CONFIG_CROSSPAD_SAMPLER_MARCEL is not set\nCONFIG_SPIRAM_MEMTEST=n\n")
    assert sd.differences(root) == []


def test_a_string_that_differs_is_a_difference(tmp_path):
    root = project(tmp_path, 'CONFIG_TINYUSB_DESC_PRODUCT_STRING="CrossPad"\n')
    assert keys(sd.differences(root)) == [("v2", "CONFIG_TINYUSB_DESC_PRODUCT_STRING", '"CrossPad"', '"Crosspad"')]


def test_every_revision_file_is_checked(tmp_path):
    root = project(tmp_path, "CONFIG_LV_USE_CUSTOM_MALLOC=y\n",
                   sdkconfig__v1=V2.replace("CONFIG_LV_USE_CUSTOM_MALLOC=y", "# CONFIG_LV_USE_CUSTOM_MALLOC is not set"),
                   sdkconfig__v2__old="CONFIG_LV_USE_CUSTOM_MALLOC=n\n")
    assert keys(sd.differences(root)) == [("v1", "CONFIG_LV_USE_CUSTOM_MALLOC", "y", "not set")]


def test_the_targets_defaults_file_is_laid_over_the_common_one(tmp_path):
    """Kconfig loads sdkconfig.defaults.<target> after sdkconfig.defaults: its line is the one that counts."""
    root = project(tmp_path, "CONFIG_LV_LOG_LEVEL=3\n", sdkconfig__defaults__esp32s3="CONFIG_LV_LOG_LEVEL=2\n",
                   sdkconfig__defaults__esp32p4="CONFIG_LV_LOG_LEVEL=5\n")
    assert sd.differences(root) == []
    root = project(tmp_path, "CONFIG_LV_LOG_LEVEL=2\n", sdkconfig__defaults__esp32s3="CONFIG_LV_LOG_LEVEL=4\n")
    (d,) = sd.differences(root)
    assert d["where"] == "sdkconfig.defaults.esp32s3:1" and d["defaults"] == "4"


def test_an_allowed_difference_passes_and_shows_its_reason(tmp_path, capsys):
    root = project(tmp_path, "CONFIG_ESP_TASK_WDT_PANIC=y\n")
    allow_file(root, {"key": "CONFIG_ESP_TASK_WDT_PANIC", "rev": "v2", "defaults": "y", "sdkconfig": "not set",
                      "why": "decided on the bench"})
    assert sd.main(["--root", str(root)]) == 0
    out = capsys.readouterr().out
    assert "allowed  sdkconfig.v2: CONFIG_ESP_TASK_WDT_PANIC is not set" in out and "decided on the bench" in out


def test_an_allow_entry_covers_only_the_values_it_names(tmp_path, capsys):
    """LOG_LEVEL 3 against 2 was excused; 4 against 2 is a new difference, and the old entry is stale."""
    root = project(tmp_path, "CONFIG_LV_LOG_LEVEL=4\n")
    allow_file(root, {"key": "CONFIG_LV_LOG_LEVEL", "rev": "v2", "defaults": "3", "sdkconfig": "2", "why": "x"})
    assert sd.main(["--root", str(root)]) == 1
    out = capsys.readouterr().out
    assert "DIFFERS  sdkconfig.v2: CONFIG_LV_LOG_LEVEL is 2" in out and "STALE" in out


def test_an_allow_entry_for_another_revision_does_not_cover_this_one(tmp_path):
    root = project(tmp_path, "CONFIG_ESP_TASK_WDT_PANIC=y\n")
    allow_file(root, {"key": "CONFIG_ESP_TASK_WDT_PANIC", "rev": "v1", "defaults": "y", "sdkconfig": "not set",
                      "why": "x"})
    assert sd.main(["--root", str(root)]) == 1


def test_an_allow_entry_that_excuses_nothing_fails(tmp_path, capsys):
    root = project(tmp_path, "CONFIG_LV_USE_CUSTOM_MALLOC=y\n")
    allow_file(root, {"key": "CONFIG_LV_USE_CUSTOM_MALLOC", "rev": "v2", "defaults": "n", "sdkconfig": "y",
                      "why": "was true once"})
    assert sd.main(["--root", str(root)]) == 1
    out = capsys.readouterr().out
    assert "STALE    sdkconfig_drift_allow.json: CONFIG_LV_USE_CUSTOM_MALLOC v2" in out and "DIFFERS" not in out


@pytest.mark.parametrize("entry, says", [
    ({"key": "CONFIG_X", "rev": "v2", "defaults": "y", "sdkconfig": "not set"}, '"why"'),
    ({"key": "CONFIG_X", "rev": "v2", "defaults": "y", "sdkconfig": "not set", "why": "  "}, '"why"'),
    ({"key": "CONFIG_X", "defaults": "y", "sdkconfig": "not set", "why": "x"}, '"rev"'),
    ("CONFIG_X", "not an object"),
])
def test_an_allow_entry_without_a_reason_or_a_field_is_a_setup_error(tmp_path, capsys, entry, says):
    root = project(tmp_path, "CONFIG_LV_USE_CUSTOM_MALLOC=y\n")
    allow_file(root, entry)
    assert sd.main(["--root", str(root)]) == 2
    assert says in capsys.readouterr().err


def test_the_same_key_and_revision_twice_in_the_allow_list_is_a_setup_error(tmp_path, capsys):
    root = project(tmp_path, "CONFIG_ESP_TASK_WDT_PANIC=y\n")
    e = {"key": "CONFIG_ESP_TASK_WDT_PANIC", "rev": "v2", "defaults": "y", "sdkconfig": "not set", "why": "x"}
    allow_file(root, e, e)
    assert sd.main(["--root", str(root)]) == 2
    assert "listed twice" in capsys.readouterr().err


def test_an_allow_list_that_is_not_json_is_a_setup_error(tmp_path, capsys):
    root = project(tmp_path, "CONFIG_LV_USE_CUSTOM_MALLOC=y\n")
    allow_file(root).write_text("{ allow: [")
    assert sd.main(["--root", str(root)]) == 2
    assert "sdkconfig_drift_allow.json" in capsys.readouterr().err


def test_no_revision_file_or_no_defaults_file_is_a_setup_error(tmp_path, capsys):
    (tmp_path / "sdkconfig.defaults").write_text("CONFIG_X=y\n")
    assert sd.main(["--root", str(tmp_path)]) == 2
    assert "no sdkconfig.v<N> file" in capsys.readouterr().err
    (tmp_path / "sdkconfig.defaults").unlink()
    (tmp_path / "sdkconfig.v2").write_text(V2)
    assert sd.main(["--root", str(tmp_path)]) == 2
    assert "sdkconfig.defaults" in capsys.readouterr().err


def test_the_last_line_for_a_key_is_the_one_that_counts(tmp_path):
    root = project(tmp_path, "CONFIG_LV_LOG_LEVEL=3\nCONFIG_LV_LOG_LEVEL=2\n")
    assert sd.differences(root) == []


# --- this repository ---------------------------------------------------------

def test_this_repositorys_defaults_agree_with_its_revisions(capsys):
    assert sd.main(["--root", str(REPO)]) == 0, capsys.readouterr().out


def test_the_shipping_revision_needs_no_allow_entry():
    """v2 is the board that ships and the only one CI builds: sdkconfig.defaults says what it builds with, with
    nothing excused. The allow-list is for v1, which no CI cell and no bench board checks."""
    assert [e for e in sd.load_allow(REPO / sd.ALLOW) if e["rev"] == "v2"] == []
    assert [d for d in sd.differences(REPO) if d["rev"] == "v2"] == []


def test_ci_runs_the_check_before_anything_is_built():
    doc = yaml.safe_load((REPO / ".github" / "workflows" / "main.yml").read_text())
    runs = [s.get("run", "") for s in doc["jobs"]["matrix"]["steps"]]
    at = [i for i, r in enumerate(runs) if "tools/sdkconfig_drift.py" in r]
    assert len(at) == 1 and runs[at[0]].strip() == "python3 tools/sdkconfig_drift.py"
    assert at[0] < next(i for i, r in enumerate(runs) if "tools/ci_matrix.py" in r)
    assert "matrix" in doc["jobs"]["build"]["needs"]
