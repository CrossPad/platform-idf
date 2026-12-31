import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "docs" / "manual"))
import build as mb  # noqa: E402


def manual(tmp, monkeypatch, **chapters):
    """A manual of its own in tmp: the same chapters, by name, in Polish and in English."""
    (tmp / "style.css").write_text("body{}", encoding="utf-8")
    (tmp / "img").mkdir()
    (tmp / "img" / "home.png").write_bytes(b"")
    en = tmp / "chapters" / "en"
    en.mkdir(parents=True)
    for name, text in chapters.items():
        for d in (en.parent, en):
            (d / f"{name}.html").write_text(text, encoding="utf-8")
    monkeypatch.setattr(mb, "ROOT", tmp)
    monkeypatch.setattr(mb, "CHAPTERS", en.parent)
    return en


def spec(tmp, name="en"):
    return {"dir": tmp / "chapters" / name, "toc_label": "Contents", "html_lang": "en",
            "title": "t", "html": "x.full.html", "pdf": "x.pdf"}


def test_toc_numbers_and_labels_the_chapters_that_are_there():
    chapters = ['<h1 id="a">Alpha</h1>', '<h1 id="b">Beta &amp; Bitter</h1>']
    out = mb.toc(chapters, "Contents")
    assert "<h1>Contents</h1>" in out                 # the label comes from the language
    assert '1. <a href="#a">Alpha' in out and '2. <a href="#b">Beta' in out
    assert "Spis" not in out


def test_polish_defaults_are_what_they_were():
    pl = mb.LANGS["pl"]
    assert pl["dir"] == mb.CHAPTERS
    assert pl["toc_label"] == "Spis treści"
    assert pl["html"] == "crosspad-instrukcja.full.html"
    assert pl["pdf"] == "CrossPad-instrukcja.pdf"
    assert mb.LANGS["en"]["dir"] == mb.CHAPTERS / "en"
    assert mb.LANGS["en"]["pdf"] == "CrossPad-instructions.pdf"


def test_assemble_points_the_pictures_out_of_the_build_folder(tmp_path, monkeypatch):
    manual(tmp_path, monkeypatch, x='<h1 id="x">X</h1><img src="img/home.png">')
    doc, count = mb.assemble(spec(tmp_path))
    assert count == 1
    assert 'src="../img/home.png"' in doc       # every language is printed from build/
    assert '<html lang="en">' in doc


def stopped(tmp_path):
    try:
        mb.assemble(spec(tmp_path))
    except SystemExit as e:
        return str(e)
    raise AssertionError("this should stop the build")


def test_a_broken_link_or_a_missing_picture_stops_the_build(tmp_path, monkeypatch):
    en = manual(tmp_path, monkeypatch, x='<h1 id="x">X</h1><a href="#nowhere">Handling</a>')
    assert stopped(tmp_path) == "broken links: nowhere"
    (en / "x.html").write_text('<h1 id="x">X</h1><img src="img/gone.png">', encoding="utf-8")
    assert stopped(tmp_path) == "missing pictures: img/gone.png"


def test_a_chapter_without_a_translation_stops_the_language(tmp_path, monkeypatch):
    en = manual(tmp_path, monkeypatch, a='<h1 id="a">A</h1>', b='<h1 id="b">B</h1>')
    (en / "b.html").unlink()
    assert stopped(tmp_path) == "no en version of: b.html"


def test_the_english_edition_builds_whole():
    doc, count = mb.assemble(mb.LANGS["en"])
    assert count == len(list(mb.CHAPTERS.glob("*.html")))
    assert "Welcome to CrossPad" in doc


def test_the_browser_is_found_on_the_machine_it_runs_on():
    calls = {}

    def fake_which(name):
        return {"msedge": r"C:\x\msedge.exe"}.get(name)

    def fake_exists(path):
        return False

    found = mb.find_chrome(None, platform="win32", exist=fake_exists, which=fake_which)
    assert found == r"C:\x\msedge.exe"          # Edge is on every Windows box

    assert mb.find_chrome("/opt/chrome", platform="win32") == "/opt/chrome"   # --chrome wins

    calls["env"] = None
    assert mb.find_chrome(None, platform="linux", exist=lambda p: False,
                          which=lambda n: None) is None                       # nothing found


def test_the_polish_original_builds_whole():
    doc, count = mb.assemble(mb.LANGS["pl"])
    assert count == len(list(mb.CHAPTERS.glob("*.html"))) > 20
    assert '<html lang="pl">' in doc
    assert "<h1>Spis treści</h1>" in doc                # the generated contents label
    assert "crosspad-instrukcja" not in doc             # names live in build.py, not the page
    assert doc.endswith("</html>\n")


def test_the_env_var_wins_over_the_search(monkeypatch):
    monkeypatch.setenv("CROSSPAD_CHROME", "/somewhere/chrome")
    assert mb.find_chrome(None, platform="linux", which=lambda n: None,
                          exist=lambda p: False) == "/somewhere/chrome"
