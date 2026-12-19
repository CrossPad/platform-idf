"""tools/manual_labels.py: the manual's screen words against the code.

The drift test replays what shipped in the v1.1.9 manual: a Firmware tab
named Library, two releases after crosspad-gui dropped it.
"""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import manual_labels as ml

ROOT = Path(__file__).resolve().parents[2]
HAVE_SOURCES = all((ROOT / d).is_dir() and any((ROOT / d).iterdir()) for d in ml.NEEDED)
needs_sources = pytest.mark.skipif(not HAVE_SOURCES, reason="component submodules not checked out")

SOURCE = r'''
#include "crosspad/fw/FwLibraryGc.hpp"
static const char* kTabs[] = {"Store", "Updates"};
lv_label_set_text(l, "SD card as USB drive");
snprintf(buf, sizeof buf, "LOADING %d%%", pct);
snprintf(buf, sizeof buf, "%ub", bars);
{ LV_SYMBOL_LEFT " ARR", arr_cb },
if (strcasecmp(verb, "MIDI_CC") == 0 && strcasecmp(what, "GIVE") == 0) {}
ui_toast_show("Say \"hi\"\n", 0);
'''


@pytest.fixture
def corpus():
    return ml.Corpus(ml.literals_of(SOURCE))


def test_include_paths_are_not_screen_text():
    lits = ml.literals_of(SOURCE)
    assert "Store" in lits and 'Say "hi"\n' in lits
    assert not any("FwLibraryGc" in l for l in lits)


@pytest.mark.parametrize("label, how", [
    ("Store", "literal"),
    ("USB drive", "phrase"),          # whole words inside one string
    ("LOADING n%", "parts"),          # the screen fills the number in
    ("2b", "parts"),                  # "%ub"
    ("◀ ARR", "phrase"),              # the arrow is a symbol macro in the code
    ("MIDI_CC GIVE", "words"),        # a verb and its argument, two strings
    ("▶", "glyph"),
])
def test_found(corpus, label, how):
    assert corpus.how(label) == how


@pytest.mark.parametrize("label", [
    "Library",            # only in an #include path
    "Stor",               # not a whole word
    "store",              # the screen says Store
    "USB card",           # both words exist, never in that order
    "SAVING n%",
])
def test_not_found(corpus, label):
    assert corpus.how(label) is None


def test_labels_keep_their_line_and_lose_inner_tags():
    page = '<p>x</p>\n<p><span class="lbl">Install <b>and</b>\n run</span> &amp; <span class="lbl">A &gt; B</span></p>\n'
    assert ml.labels_of(page) == [(2, "Install and run"), (3, "A > B")]


def test_listed_label_passes_and_a_stale_line_is_reported(corpus):
    labels = {"device_CrossPad.py": ["15-padmix.html:23"], "Store": ["20.html:9"]}
    allowed = {"device_CrossPad.py": "a file on the computer", "Gone": "was used once"}
    missing, unused = ml.check(labels, corpus.literals, allowed)
    assert missing == [] and unused == ["Gone"]


def _tree(tmp_path, chapter: str, allowed: str = "") -> Path:
    for rel in ml.NEEDED:
        (tmp_path / rel).mkdir(parents=True)
        (tmp_path / rel / "x.cpp").write_text(SOURCE, encoding="utf-8")
    ch = tmp_path / ml.CHAPTERS
    ch.mkdir(parents=True)
    (ch / "20-aktualizacje.html").write_text(chapter, encoding="utf-8")
    if allowed:
        (tmp_path / ml.ALLOWED).write_text(allowed, encoding="utf-8")
    return tmp_path


def test_exit_codes(tmp_path, capsys):
    ok = _tree(tmp_path / "ok", '<span class="lbl">Store</span> <span class="lbl">x.py</span>',
               "# why\nx.py  # a file on the computer\n")
    assert ml.main(["--root", str(ok)]) == 0
    bad = _tree(tmp_path / "bad", '<td><span class="lbl">Library</span></td>')
    assert ml.main(["--root", str(bad)]) == 1
    assert 'docs/manual/chapters/20-aktualizacje.html:1: "Library" is not a string in the code' in capsys.readouterr().out
    empty = tmp_path / "empty"
    (empty / ml.CHAPTERS).mkdir(parents=True)
    assert ml.main(["--root", str(empty)]) == 2


@needs_sources
def test_the_manual_matches_the_code(capsys):
    assert ml.main([]) == 0, capsys.readouterr().out


@needs_sources
def test_the_library_tab_is_caught():
    labels = ml.manual_labels(ROOT)
    labels["Library"] = ["docs/manual/chapters/20-aktualizacje.html:10"]
    missing, _ = ml.check(labels, ml.source_literals(ROOT), ml.allowed_labels(ROOT))
    assert missing == ["Library"]
