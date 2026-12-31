# The manual, and its languages

`build.py` in this folder prints the user manual: one `<section>` per file in a
language's chapter directory, taken in name order, with the contents page
regenerated from the `<h1 id>` of every chapter after it, `style.css` inlined,
and the PDF printed by headless Chrome (A4, a chapter a page, page numbers in
the footer).

| language | chapters | command | PDF |
|---|---|---|---|
| Polish (the original) | `chapters/*.html` | `python3 docs/manual/build.py` | `CrossPad-instrukcja.pdf` |
| English (a translation of it) | `chapters/en/*.html` | `python3 docs/manual/build.py --lang en` | `CrossPad-instructions.pdf` |

`--html-only` stops at the page and needs no browser. The browser is looked for
per platform: `--chrome PATH`, then `$CROSSPAD_CHROME`, then the usual names,
`msedge.exe` among them.

## The rules a translation follows

A translated chapter is a translation, not a rewrite: same `<section>`, same
`<h1>/<h2>` structure, same `<ul>`s, the same `<span class="lbl">` for words
that appear on the device's screen, the same images (`src="img/…"`, shared —
the screenshots show device UI, which today is English anyway).

Both editions change together: a fact corrected in one is corrected in the
other in the same pull request. `build.py` stops when a chapter exists only in
Polish, when an `href="#…"` points at an id no chapter in that language defines
(the ids are the same in both), and when a picture is missing. It cannot see a
sentence changed in one language only; `git diff --stat docs/manual/chapters`
should name each file twice.

Written in each language by hand:

- **The version line on the cover and in the tip box**, which is the part of a
  manual that goes stale first. Both editions say v1.2.3 (26 December 2026),
  and once more under the specification table.
  Bump both at a release, in the same PR as the release notes.

## Each fact has one chapter

A reader who meets the same thing explained three times wonders which one is
right, and two of them go stale. So a fact is written in the chapter below and
the others link to it:

| fact | chapter, id |
|---|---|
| the sockets, and their names on the case and on the screen | `03-budowa.html`: `budowa`, `wejscia-wyjscia` |
| charging, on and off, which card | `04-start.html`: `ladowanie`, `zasilanie`, `karta` |
| recording a voice, a first beat and where it is kept, connecting a guitar, step by step | `04a-przepisy.html`: `glos`, `rytm`, `gitara` |
| how REC, DUB and PLAY end a recording | `05-obsluga.html`: `recdub` |
| changing a value, START/END markers, the bar on top, the drawer | `05-obsluga.html`: `wartosci`, `znaczniki`, `szuflada` |
| converting a kit | `06-kity.html`: `konwersja` |
| the FX window, recording to a song, a loop from a phone | `11-recorder.html`: `fx`, `doutworu`, `wlasnyplik` |
| the input pair, what the computer records, feedback | `14-mixer.html`: `para`, `route` |
| USB modes, the "USB serial mode?" question, hearing the computer, the card as a USB drive | `16-komputer.html`: `komputer`, `slyszekomputer`, `usbdysk` |
| MIDI clock | `17-midi.html`: `zegar` |
| Wi-Fi, a backup of the settings | `18-ustawienia.html`: `wifi`, `kopia` |
| folders on the card | `19-pliki.html`: `pliki` |
| copying your own work to a computer, recordings a kit points at | `19-pliki.html`: `kopiapracy` |
| slots, what an update keeps, More | `20-aktualizacje.html`: `aktualizacje`, `przed`, `more` |
| no sound | `21-problemy.html`: `cisza` |

A term is explained in one clause where it is first met, and once more in the
glossary (`23-slownik.html`), which only sums up and links.

An app is called what the MODE map calls it: Seq, Record, Pitch, Pad Mix, DAW,
Update, Setup. The full names stand once, in `02a-skrot.html`.

A picture shows the screen in use (a wave with its markers, a loop with its
cuts), 320×240 doubled to 640×480. To point at a part of it, wrap the image in
`<span class="pic">` and add `<i style="left:…%;top:…%">1</i>` for each number;
the caption or the list beside it says what the numbers are.

The manual is for someone who has never held a sampler. CDC verbs, SysEx frames
and the full MIDI tables belong in `docs/subsystems/`.

## The words on the screen are checked

`python3 tools/manual_labels.py` (CI job `manual labels`) reads every
`<span class="lbl">` of every chapter, in every language, and fails on a word
that is not a string in the firmware's sources (`main/` and the component
submodules, which must be checked out). So mark with `lbl` only what the screen
prints, as it prints it: a renamed key or a removed tab then fails the pull
request that renames or removes it, not a reader two releases later. Numbers,
`n`, `…`, `<name>` and arrows stand for what the screen fills in and are not
looked up. A name that is not firmware text (a DAW's folder, a script's file
name) goes in `labels-not-in-code.txt` with the reason. Text outside `lbl`,
and whether a key is where the chapter says, is still read by a person.

## The words of the English edition

British spelling, "you", short sentences. The glossary (`en/23-slownik.html`)
fixes the terms; these are the ones easily written two ways:

| write | not |
|---|---|
| transport bar | top bar, bar on top |
| button (on the screen or the case) | key: that is the musical key in Pitch, and a computer keyboard |
| part (of a song), the screen says SEQ | section |
| scene (a loop of Seq) | pattern: that is FL Studio's word |
| strip (in Mixer, and the bar strip of Seq) | channel, fader |
| count-in, input pair, Shipping mode | pre-roll, pair of inputs, ship mode |
| Mixer, Sampler, Slicer (apps, no article) | the Mixer |
| at first | by default |

After a change, build both PDFs and look at the pages: English runs a little
longer, and a line too many moves a box or a table row to a page of its own.
