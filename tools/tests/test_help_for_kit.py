"""tools/help_for_kit.py: the Help page as one kit's image shows it."""
import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import help_for_kit  # noqa: E402

PAGE = """# CrossPad

<!-- kit: home-pads -->
## MODE map

- 1 Sampler: play a kit <!-- kit: sampler -->
- 14 Help: this page

<!-- kit: sampler sample-engine -->
## Kits

- Kits live on the card.

## Volume

- Settings > Audio.
- The Mixer, OUT tab. <!-- kit: mixer -->
- No Mixer here. <!-- kit: !mixer -->
"""


def test_a_kit_with_everything_keeps_the_page_and_loses_the_marks():
    out = help_for_kit.filter_help(PAGE, {"home-pads", "sampler", "sample-engine", "mixer"})
    assert "<!--" not in out
    assert "- 1 Sampler: play a kit\n" in out
    assert "## Kits" in out and "- The Mixer, OUT tab.\n" in out
    assert "No Mixer here" not in out


def test_a_kit_without_an_app_loses_its_lines_and_sections():
    out = help_for_kit.filter_help(PAGE, {"home-pads"})
    assert "Sampler" not in out and "## Kits" not in out and "Kits live" not in out
    assert "- 14 Help: this page" in out
    assert "- No Mixer here.\n" in out and "OUT tab" not in out
    assert "\n\n\n" not in out


def test_a_section_mark_ends_at_the_next_heading():
    out = help_for_kit.filter_help(PAGE, {"mixer"})
    assert "## MODE map" not in out and "14 Help" not in out
    assert "## Volume" in out and "- Settings > Audio." in out


@pytest.mark.parametrize("page", [
    "<!-- kit: sampler -->\n- a line, not a heading\n",
    "## A\n\n<!-- kit: sampler -->\n",
    "## A\n- text <!-- a note --> more\n",
])
def test_a_mark_the_page_cannot_be_filtered_by_is_an_error(page):
    with pytest.raises(help_for_kit.MarkError):
        help_for_kit.filter_help(page, set())


def test_the_minimal_kit_reads_nothing_it_lacks():
    """The page as config/profiles/minimal.json stages it."""
    page = (ROOT / "main/docs/instructions.md").read_text(encoding="utf-8")
    out = help_for_kit.filter_help(page, {"instructions", "settings", "update", "home-list"})
    for word in ("Sampler", "Mixer", "Arrange", "MODE map", "kit browser", "<!--"):
        assert word not in out, word
    assert "## Home" in out and "- Instructions: this page" in out


def test_the_studio_kit_reads_the_page_as_it_was_written():
    page = (ROOT / "main/docs/instructions.md").read_text(encoding="utf-8")
    out = help_for_kit.filter_help(page, {
        "sampler", "sequencer", "arrange", "recorder", "slicer", "pitchplay", "pad-mixer", "mixer",
        "dawcontrol", "instructions", "settings", "update", "sample-engine", "home-pads"})
    assert "<!--" not in out and "## Home" not in out
    for pad in range(1, 17):
        assert f"\n- {pad}" in out, pad


def test_the_staged_page_is_the_same_bytes_on_every_system(tmp_path, monkeypatch):
    # The assets id is a hash of this file: a CRLF from Windows gave the same commit another id.
    src, out = tmp_path / "in.md", tmp_path / "out.md"
    src.write_bytes("# Page\n\n- one\n".encode())
    monkeypatch.setattr(sys, "argv", ["help_for_kit.py", str(src), str(out), "--has", "home-pads"])
    assert not help_for_kit.main()
    assert out.read_bytes() == src.read_bytes()
