# Sequences and the Song planner (replaces the Song app)

Source: Steve's PRD "Sequences and Song planner" (3 Dec 2026, UX2000 after v1.1)
and his LVGL sketch `cp_seq.{h,c}`. We take the screens and the behaviour; the
code is ours (crosspad-arrange C++, core model and engine).

## Intent

Arrange is one long timeline; building a song means scrolling, copying and
lining up on a 320x240 screen, and trying another order live is hard. Split a
song into up to 16 named parts on the pads, launch them live in time, edit one
at a time, chain them into a song by pressing pads. **The Song app (scene
blocks of the pattern sequencer) goes away; this replaces it.**

Non-goals (PRD): per-track clip launching, per-sequence tempo or metre, scene
crossfades, follow actions beyond NEXT.

## Approaches considered

- **A — sections of the one timeline (chosen).** A sequence is a named range
  of bars of the existing `AudioSong` timeline; sequences lie back to back.
  The engine plays a *plan*: a list of (source range -> play position) steps,
  applied to the flattened arrangement. Freeze, elements, bounce, takes, HIL
  verbs keep working on the source timeline unchanged.
- **B — a clip pool per sequence (PRD §06 literally).** Every clip owner
  (AudioSong, engine, freeze keys, elements, bake, Live export, verbs) would
  change; song.json v7. Weeks, and every Arrange feature re-tested. Rejected:
  same behaviour for the user, far more risk.

## Model (core, `AudioSong`)

```cpp
struct SongSeq {            // a slot; bars == 0 = free
    std::string name;       // <= 11 chars
    uint32_t start = 0;     // first bar on the timeline
    uint16_t bars = 0;      // 1..64 from the UI; a legacy song may be longer
    uint8_t  color = 0;     // 0..5 teal blue amber red purple lime
    uint8_t  launch = Bar;  // Now, Beat, Bar, End
    uint8_t  then = Loop;   // Loop, Next, Stop
};
SongSeq seqs[16];                       // slot = pad (pad 0 bottom left)
struct SongEntry { uint8_t seq, repeat; };
std::vector<SongEntry> order;           // <= 64, the Song planner
```

- song.json keys `seqs` and `order` (absent = none; old firmware ignores and
  drops them, as with the clip sets). No version bump.
- **Old song** (no `seqs`, not empty): one sequence "SONG" over `playEnd()`
  and one entry; it plays exactly as before (identity plan).
- **Create** in a free slot: appended after the last sequence's end, last
  used length, next colour; it does not play.
- **Length**: shorter leaves the clips in the gap (hidden, a badge counts
  them; longer brings them back); longer uses the gap first, then inserts bars
  after it (`insertBars`), shifting later sequences.
- `insertBars`/`deleteBars` move sequences: a sequence containing the point
  grows/shrinks, later ones shift.
- **Copy A->B**: B gets A's header and A's clips copied to a new range
  appended at the end (`copyRange`/`pasteRange`). **Clear**: clips in range
  cleared, slot freed; song entries pointing at it stay greyed and play
  silence of the old length. **Swap (PAD)**: slots swap, entries follow.

## Engine (core, `SongEngine`)

A *plan* maps play position to source timeline, in ticks (96 per beat, so a
tempo change keeps it): steps `{dst, src, len, slot, entry, pass}`. `rebuild()`
flattens the song and, in a sequence mode, cuts and shifts every segment and
every seq span (`SongSpan::scene` carries the phase) through the plan.

- **Timeline mode** (Arrange, as today): no plan. Arrange opened on a sequence
  sets the loop region to that sequence.
- **Live mode** (SEQS pads): the plan is linear, no wrap; the worker keeps it
  extended a few seconds past the ring with further passes (THEN = LOOP),
  the next used slot (NEXT) or an end (STOP). A launch picks the first
  quantize line (NOW = as soon as possible, BEAT, BAR on the sequence's own
  bar grid, END = end of the pass; END while stopped = NOW) far enough ahead
  for the ring, cuts the plan there, appends the new sequence and re-mixes the
  ring from that point: the change lands on its sample. Pressing the queued pad
  again cancels.
- **Song mode** (PLAY in the planner): the plan is the entries with repeats,
  then stop. LOOP over the selected entries is the loop region in play space.
  Export WAV / Live set render Song mode.
- `ISongEngine` gains `seqLaunch(slot)`, `seqCancel()`, `seqPlaySong(entry)`,
  `seqState()` (playing / queued slot, fraction, entry, pass, bars into the
  sequence or the song).

## UI (crosspad-arrange)

Steve's layout under the 40 px top bar, root y 40, soft keys 42 px high at
y 194; touch targets >= 34 px except the 26 px song strip.

- **SEQS**: 4x4 tiles in pad order; number, length, name, a dot per track with
  content; playing = full colour + progress line, queued = amber ring + NEXT,
  empty = 1 px outline and "+". Keys SONG ▸ · Q (launch of the selected) ·
  EDIT · OPEN ▸. Pads as PRD §05 (act on release; hold A + press B copies).
- **Sequence · arrange**: the Arrange app limited to the sequence: ruler from
  bar 1 to its length, loop = the sequence, scroll bounded. Keys ◀ · name·len
  (EDIT) · ▶ · SEQS.
- **EDIT**: NAME (keyboard), LENGTH 1-64, COLOR (6), PAD (swap), LAUNCH, THEN;
  keys DUP · CLEAR (second press within 2 s) · DONE.
- **SONG planner**: song strip (one block per entry, xN, playhead, tap =
  jump), rows of 36 px (pad number in its colour, name, xN key, playing row
  mint edge + pass), keys ▲ ▼ DEL SEQS; pads insert below the selected row,
  the selected row's own pad adds +1; encoder turn = row, hold+turn = xN,
  click = play from the row.
- LEDs: playing full colour, queued amber 4 Hz, used 20 %, empty off; planner:
  the selected row's pad white.

## Removing Song

The crosspad-song app leaves the firmware's app list; the home screen slot it
had opens Arrange's SEQS. The pattern sequencer's own scene song mode stays in
the Sequencer (it is not the Song app's).

## Left to the builder

The 5 ms fade where a clip is cut at a sequence end (the engine has no fades
today: first version cuts on the sample, as block ends already do); MIDI clock
transport in live vs Song mode (PRD open question 4: follows the song engine's
transport, as now); per-sequence mutes (PRD open question 2: not built).
