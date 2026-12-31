"""hil_torture_song.py gets out of Arrange's songs and SEQS before it plays:
on SEQS the pads are buttons, and a take played there records nothing."""
import random
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import hil_torture_song as tool  # noqa: E402

KEYS = {"OPEN": (4, 194, 75, 42), "EDIT": (83, 194, 75, 42)}


class FakeBoard:
    """Arrange as the tool sees it over CDC: the songs over SEQS over the lanes."""

    def __init__(self, screen="songs", seqs=(), open_works=True):
        self.screen = screen
        self.seqs = set(seqs)
        self.open_works = open_works
        self.sent: list[str] = []
        self.out = b""
        self.s = self

    # the serial port, for Torture.rows() and Torture.burst()
    def reset_input_buffer(self):
        self.out = b""

    def write(self, data: bytes):
        for line in data.decode().split("\r\n"):
            if line:
                self.out += (self.reply(line) + "\r\n").encode()

    def read(self, _n):
        out, self.out = self.out, b""
        return out

    def cmd(self, verb, prefix="", secs=2.0):
        text = self.reply(verb)
        i = text.find(prefix)
        return text[i:] if prefix and i >= 0 else text

    def widgets(self):
        if self.screen == "songs":
            return [("\uf053  SONGS", 4, 42, 92, 22), ("ZZ_SCENES", 6, 170, 300, 30), (tool.SONG, 6, 204, 300, 30)]
        if self.screen == "seqs":
            cells = [(str(k + 1), 4 + 79 * (k % 4), 155 - 37 * (k // 4), 75, 35) for k in range(16)]
            return cells + [(name, *box) for name, box in KEYS.items()]
        return [("ZZ_TORTURE", 6, 42, 52, 22), ("SEQS", 240, 211, 74, 28)]

    def reply(self, line: str) -> str:
        self.sent.append(line)
        verb, *args = line.split()
        if verb == "TOPBAR":
            return f"TOPBAR: transport=1 map=0 pads={'Sampler' if self.screen == 'lanes' else tool.SEQS_LOGIC}"
        if verb == "ASONG" and not args:
            return f"ASONG: ok=1 len=4 play=0 project={tool.SONG}"
        if verb == "UI_TREE":
            rows = [f"UITREE: i={i} p=0 cls=obj x={x} y={y} w={w} h={h} int=1 hit=1 text={text}"
                    for i, (text, x, y, w, h) in enumerate(self.widgets())]
            return "\r\n".join(rows + [f"UITREE: end n={len(rows)}"])
        if verb == "ASEQS" and not args:
            rows = [f"SEQS: slot={k} start={8 * i} bars=8 name=SEQ {k + 1}" for i, k in enumerate(sorted(self.seqs))]
            return "\r\n".join(rows + ["SEQS: order=", "SEQS: mode=0 play=0 slot=-1"])
        if verb == "TOUCH_TAP":
            x, y = int(args[0]), int(args[1])
            at = [t for t, wx, wy, w, h in self.widgets() if wx <= x < wx + w and wy <= y < wy + h]
            if self.screen == "songs" and tool.SONG in at:
                self.screen = "seqs"
            elif self.screen == "seqs" and "OPEN" in at and self.seqs and self.open_works:
                self.screen = "lanes"
        if verb == "PAD_RELEASE" and self.screen == "seqs":
            self.seqs.add(int(args[0]))
        return "OK"


def torture(board) -> tool.Torture:
    t = object.__new__(tool.Torture)
    t.b = board
    t.rng = random.Random(1)
    return t


@pytest.fixture(autouse=True)
def no_waiting(monkeypatch):
    clock = [0.0]
    monkeypatch.setattr(tool.time, "sleep", lambda s: clock.__setitem__(0, clock[0] + s))
    monkeypatch.setattr(tool.time, "time", lambda: clock.__setitem__(0, clock[0] + 0.01) or clock[0])


def test_a_new_song_is_picked_given_a_sequence_and_opened():
    b = FakeBoard("songs")
    assert torture(b).lanes() == "seq 1"
    assert b.screen == "lanes"
    assert "PAD_PRESS 0 100" in b.sent


def test_a_song_with_sequences_opens_one_of_them_without_pressing_a_pad():
    b = FakeBoard("seqs", seqs={2, 5})
    assert torture(b).lanes() in ("seq 3", "seq 6")
    assert b.screen == "lanes"
    assert not [s for s in b.sent if s.startswith("PAD_")]


def test_in_the_lanes_nothing_is_touched():
    b = FakeBoard("lanes", seqs={0})
    assert torture(b).lanes() == ""
    assert b.sent == ["TOPBAR"]


def test_staying_on_seqs_is_a_bench_error_not_a_silent_run():
    b = FakeBoard("seqs", seqs={0}, open_works=False)
    with pytest.raises(tool.BenchError, match="stayed on SEQS"):
        torture(b).lanes()


def test_a_take_without_a_note_fails():
    class Deaf(FakeBoard):
        def reply(self, line):
            if line.startswith("ASONG_TRK"):
                return "ATRK: t=0 kind=s route=0 blocks=0\r\nATRK: used=1 armed=0"
            if line.startswith("ASONG_SEQ"):
                return "ASEQ: track=0 take=0"
            if line.startswith("ASONG"):
                return "ASONG: ok=1 len=4 play=1"
            return super().reply(line)

    t = torture(Deaf("lanes", seqs={0}))
    t.failures, t.step = [], 7
    assert "0 notes" in t.take("REC")
    assert len(t.failures) == 1 and "no note on the track" in t.failures[0]
