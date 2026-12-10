"""tools/check_image_budget.py: the PSRAM pages of a built image against config/image_budget.json.

The ELFs here are section tables only, laid out the way IDF's linker script lays
out an image with SPIRAM_FETCH_INSTRUCTIONS + SPIRAM_RODATA: the addresses and
sizes of platform-idf's v2 image, no contents.
"""
import json
import struct
import sys
from pathlib import Path

import pytest
import yaml

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import check_image_budget as cib
import ci_matrix

PAGE = 65536
IROM, DROM = 0x42000020, 0x3C000020
PROGBITS, NOBITS = 1, 8
A, AX, WA = 0x2, 0x6, 0x3
# A local v2 build of 2026-12-02: 51 pages, 39 of them code.
TEXT, APPDESC, RODATA = 2541384, 320, 770744


def align_up(n, to):
    return -(-n // to) * to


def make_elf(path, text=TEXT, rodata=RODATA, spiram=True):
    """An ELF32 with the sections the image's layout is read from."""
    text_pages = align_up(0x20 + text, PAGE)
    rodata_at = DROM + text_pages
    rodata_end = rodata_at + APPDESC + rodata
    reserved_end = align_up(rodata_end, PAGE)
    sections = [
        ("", 0, 0, 0, 0),
        (".iram0.text", PROGBITS, AX, 0x40378404, 100911),
        (".dram0.bss", NOBITS, WA, 0x3FCA0000, 90752),
        (".flash.text", PROGBITS, AX, IROM, text),
        (".flash_rodata_dummy", NOBITS, WA, DROM, text_pages),
        (".flash.appdesc", PROGBITS, A, rodata_at, APPDESC),
        (".flash.rodata", PROGBITS, WA, rodata_at + APPDESC, rodata),
        (".flash.rodata_noload", NOBITS, A, rodata_end, 11415),
    ]
    if spiram:
        sections += [
            (".ext_ram.dummy", NOBITS, WA, DROM, reserved_end - DROM),
            (".ext_ram.bss", NOBITS, WA, reserved_end, 111612),
            (".ext_ram_noinit", PROGBITS, WA, reserved_end + 111612, 0),
        ]
    sections.append((".debug_info", PROGBITS, 0, 0, 40_000_000))
    sections.append((".shstrtab", 3, 0, 0, 0))

    names = b""
    offsets = []
    for name, *_ in sections:
        offsets.append(len(names))
        names += name.encode() + b"\0"
    names_at = 52
    shoff = names_at + len(names)
    header = struct.pack("<16sHHIIIIIHHHHHH", b"\x7fELF\x01\x01\x01" + bytes(9), 2, 94, 1, 0x403792DC, 0, shoff,
                         0x300, 52, 0, 0, 40, len(sections), len(sections) - 1)
    table = b""
    for (name, sh_type, flags, addr, size), name_off in zip(sections, offsets):
        if name == ".shstrtab":
            table += struct.pack("<10I", name_off, sh_type, flags, 0, names_at, len(names), 0, 0, 1, 0)
        else:
            table += struct.pack("<10I", name_off, sh_type, flags, addr, 0, size, 0, 0, 1, 0)
    path.write_bytes(header + names + table)
    return path


@pytest.fixture(autouse=True)
def outside_actions(monkeypatch):
    """The suite runs in CI too, where the tool would add its annotation to every failure."""
    monkeypatch.delenv("GITHUB_ACTIONS", raising=False)


@pytest.fixture
def budget(tmp_path):
    p = tmp_path / "image_budget.json"
    p.write_text(json.dumps({"page_bytes": PAGE,
                             "baseline": {"v2": {"full": {"pages": 51, "reason": "what main takes"}}}}))
    return p


def run(capsys, elf, budget, kit="full", rev="v2", extra=()):
    code = cib.main(["--rev", rev, "--kit", kit, "--elf", str(elf), "--budget", str(budget), *extra])
    return code, capsys.readouterr().out.splitlines()


def test_reads_the_numbers_size_prints(tmp_path):
    by_name = {s.name: s for s in cib.read_sections(make_elf(tmp_path / "a.elf"))}
    assert (by_name[".flash.text"].addr, by_name[".flash.text"].size) == (1107296288, 2541384)
    assert (by_name[".ext_ram.dummy"].addr, by_name[".ext_ram.dummy"].size) == (1006632992, 3342304)
    assert (by_name[".flash.rodata"].addr, by_name[".flash.rodata"].size) == (1009189216, 770744)


def test_an_image_at_its_baseline_passes_and_says_how_far_the_next_page_is(tmp_path, capsys, budget):
    code, out = run(capsys, make_elf(tmp_path / "a.elf"), budget)
    assert code == 0
    assert out == [
        "PSRAM image pages (rev v2, kit full): 51, baseline 51",
        "  39 code + 12 constants, 64 kB each (.ext_ram.dummy 3342304 B)",
        "  code        2541384 B,  14488 B to its next page",
        "  constants    771064 B,  15336 B to its next page",
        "  headroom to the next page: 14488 B",
    ]


def test_code_that_ends_exactly_on_its_boundary_has_no_headroom_and_no_extra_page(tmp_path, capsys, budget):
    code, out = run(capsys, make_elf(tmp_path / "a.elf", text=TEXT + 14488), budget)
    assert code == 0
    assert out[0].endswith(": 51, baseline 51") and out[-1] == "  headroom to the next page: 0 B"


def test_one_byte_of_code_past_the_boundary_is_a_page_and_fails(tmp_path, capsys, budget):
    code, out = run(capsys, make_elf(tmp_path / "a.elf", text=TEXT + 14488 + 1), budget)
    assert code == 1
    assert out[0] == "PSRAM image pages (rev v2, kit full): 52, baseline 51"
    assert out[1] == "  40 code + 12 constants, 64 kB each (.ext_ram.dummy 3407840 B)"
    assert out[-2].startswith("OVER THE BASELINE by 1 page: 64 kB of PSRAM the UI loses.")
    assert "baseline.v2.full.pages in config/image_budget.json" in out[-2]
    assert out[-1] == "  one page back: 1 B less code, or 50200 B less constants"


def test_constants_past_their_boundary_are_a_page_too(tmp_path, capsys, budget):
    code, out = run(capsys, make_elf(tmp_path / "a.elf", rodata=RODATA + 15336 + 1), budget)
    assert code == 1
    assert out[0] == "PSRAM image pages (rev v2, kit full): 52, baseline 51"
    assert out[1].startswith("  39 code + 13 constants")


def test_two_pages_over_says_two(tmp_path, capsys, budget):
    code, out = run(capsys, make_elf(tmp_path / "a.elf", text=TEXT + 2 * PAGE), budget)
    assert code == 1 and out[-2].startswith("OVER THE BASELINE by 2 pages: 128 kB")


def test_a_kit_without_a_baseline_is_reported_and_never_fails(tmp_path, capsys, budget):
    elf = make_elf(tmp_path / "a.elf", text=TEXT + 5 * PAGE)
    for kit, rev in (("grain", "v2"), ("full", "v1")):
        code, out = run(capsys, elf, budget, kit=kit, rev=rev)
        assert code == 0
        assert out[0] == f"PSRAM image pages (rev {rev}, kit {kit}): 56, no baseline for this kit (reported only)"
        assert not any("OVER" in line for line in out)


def test_an_image_under_its_baseline_passes_and_asks_for_the_lower_number(tmp_path, capsys, budget):
    code, out = run(capsys, make_elf(tmp_path / "a.elf", text=TEXT - PAGE), budget)
    assert code == 0
    assert out[0].endswith(": 50, baseline 51")
    assert out[-1] == ("  under the baseline by 1: lower baseline.v2.full.pages "
                       "in config/image_budget.json to keep the gain")


def test_a_gated_kit_whose_elf_cannot_be_read_is_not_green(tmp_path, capsys, budget):
    code, out = run(capsys, tmp_path / "absent.elf", budget)
    assert code == 2 and "cannot read" in out[0]
    (tmp_path / "text.elf").write_text("not an image")
    code, out = run(capsys, tmp_path / "text.elf", budget)
    assert code == 2 and out[0].endswith("not a 32-bit little-endian ELF")
    code, out = run(capsys, make_elf(tmp_path / "flash.elf", spiram=False), budget)
    assert code == 2 and "no .ext_ram.dummy section" in out[0]
    elf = make_elf(tmp_path / "cut.elf")
    elf.write_bytes(elf.read_bytes()[:-100])
    code, out = run(capsys, elf, budget)
    assert code == 2 and "damaged section table" in out[0]


def test_an_unreadable_elf_of_a_kit_without_a_baseline_does_not_fail_its_cell(tmp_path, capsys, budget):
    code, out = run(capsys, tmp_path / "absent.elf", budget, kit="grain")
    assert code == 0 and "cannot read" in out[0]


def test_the_summary_gets_the_report_as_markdown_pass_or_fail(tmp_path, capsys, budget):
    summary = tmp_path / "summary.md"
    summary.write_text("### earlier step\n")
    run(capsys, make_elf(tmp_path / "a.elf"), budget, extra=["--summary", str(summary)])
    code, out = run(capsys, make_elf(tmp_path / "b.elf", text=TEXT + PAGE), budget, extra=["--summary", str(summary)])
    text = summary.read_text()
    assert code == 1
    assert text.startswith("### earlier step\n### rev v2, kit full — PSRAM pages of the image\n```\n")
    assert text.count("### rev v2, kit full") == 2 and text.count("```") == 4
    assert "  headroom to the next page: 14488 B\n" in text
    assert text.endswith(out[-1] + "\n```\n") and "OVER THE BASELINE by 1 page" in text


def test_actions_gets_an_error_annotation_only_when_the_gate_fails(tmp_path, capsys, budget, monkeypatch):
    monkeypatch.setenv("GITHUB_ACTIONS", "true")
    _, out = run(capsys, make_elf(tmp_path / "a.elf"), budget)
    assert not any(line.startswith("::error") for line in out)
    _, out = run(capsys, make_elf(tmp_path / "b.elf", text=TEXT + PAGE), budget)
    assert out[-1] == "::error title=PSRAM pages::rev v2, kit full: 52 pages, baseline 51 (config/image_budget.json)"
    monkeypatch.delenv("GITHUB_ACTIONS")
    _, out = run(capsys, make_elf(tmp_path / "b.elf", text=TEXT + PAGE), budget)
    assert not any(line.startswith("::error") for line in out)


def test_the_committed_baseline_gates_only_the_v2_default_kit_and_says_why():
    budget = json.loads((ROOT / "config" / "image_budget.json").read_text())
    assert budget["page_bytes"] == PAGE
    assert {rev: sorted(kits) for rev, kits in budget["baseline"].items()} == {"v2": [ci_matrix.DEFAULT_KIT]}
    entry = budget["baseline"]["v2"][ci_matrix.DEFAULT_KIT]
    assert isinstance(entry["pages"], int) and entry["pages"] > 0
    reason = entry["reason"]
    assert reason.strip() == reason and len(reason) >= 20 and "\n" not in reason


def test_the_build_job_runs_the_check_on_the_elf_it_built_for_every_cell():
    doc = yaml.safe_load((ROOT / ".github" / "workflows" / "main.yml").read_text())
    steps = doc["jobs"]["build"]["steps"]
    at = [i for i, s in enumerate(steps) if "check_image_budget.py" in s.get("run", "")]
    assert len(at) == 1
    step = steps[at[0]]
    assert "--rev ${{ matrix.rev }}" in step["run"] and "--kit ${{ matrix.kit }}" in step["run"]
    assert '--summary "$GITHUB_STEP_SUMMARY"' in step["run"]
    assert "--elf" not in step["run"] and "--budget" not in step["run"]
    assert "if" not in step and "continue-on-error" not in step
    build = next(i for i, s in enumerate(steps) if s.get("name", "").startswith("Build (rev"))
    uploads = [i for i, s in enumerate(steps) if "upload-artifact" in s.get("uses", "")]
    assert build < at[0] and all(i < at[0] for i in uploads)
