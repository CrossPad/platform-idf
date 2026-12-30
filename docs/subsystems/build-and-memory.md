# Build and memory: why the image is built the way it is

> Source of truth for this subsystem. `CLAUDE.md` keeps the rule for each bullet in Build Gotchas; when behaviour changes, update this file.

Each bullet is a decision with the measurement that forced it. The rule that follows from it is in `CLAUDE.md`, Build Gotchas.

- **A checked-in `sdkconfig.v*` wins over `sdkconfig.defaults`, and LVGL's allocator does not depend on either.** Kconfig loads `sdkconfig.defaults` (then `sdkconfig.defaults.esp32s3`) first and the revision's `sdkconfig.v*` on top, so for every key the revision file holds, a `choice` included, the revision file decides; a `sdkconfig.defaults` line only takes effect for a key that file lacks (a new option, a sdkconfig generated from scratch). Measured 2026-12-10 (ESP-IDF 5.5.4, esp-idf-kconfig 2.5.3): `sdkconfig.defaults` said `CONFIG_LV_USE_CLIB_MALLOC=y` and `build_v2/config/sdkconfig.json` had `LV_USE_CUSTOM_MALLOC`; `LV_ATTRIBUTE_FAST_MEM_USE_IRAM=y` and another `DSP_MAX_FFT_SIZE_*` member appended to `sdkconfig.defaults` left it byte-identical. Earlier text here said the opposite; what it had measured was a build whose sdkconfig landed on `CLIB`, where `main/lvgl_mem_psram.c`'s `LV_STDLIB_CUSTOM` hooks compile to nothing and every LVGL widget costs ~48 B of internal RAM (internal RAM free: launcher 28 kB without the PSRAM allocator, 63 kB with it; Sampler+kit 4.7 kB against 63 kB). That can still happen: `sdkconfig.v1` builds `CLIB` today, `sdkconfig.v2` `CUSTOM`. So `lv_malloc_core`/`lv_realloc_core`/`lv_free_core` are routed through `-Wl,--wrap` in `main/CMakeLists.txt`, outside the Kconfig guard — that holds however a sdkconfig lands the choice, and the wrap must stay. Verify with `crosspad-hil` `mem --blocks`: the `<=64`/`<=128` used-block counts should match the launcher baseline, and the internal-RAM win should show up as `psram_blocks` growing instead. Two files saying different things about one key is how this went unnoticed: `python3 tools/sdkconfig_drift.py` (CI, `matrix` job; test `tools/tests/test_sdkconfig_drift.py`) lists every key set in `sdkconfig.defaults` whose value differs in a `sdkconfig.v*`, and the deliberate differences are in `config/sdkconfig_drift_allow.json`, each with its reason.
- **exFAT is a build option, off by default: `-DCROSSPAD_SD_EXFAT=ON`.** It works
  on the hardware, but we recommend **a card formatted as FAT32**; a 64 GB card
  works that way in the default build, and no release has the option on. Before
  you pass on a build with it, read FatFs' own notes on exFAT.
  Cards over 32 GB are sold as exFAT. ESP-IDF has `#define FF_FS_EXFAT 0` in
  FatFs' `ffconf.h` and no Kconfig for it, so with the option the top-level
  `CMakeLists.txt` copies the IDF's `fatfs` component to
  `build_<rev>/idf_patched/` with two lines changed, and stops the build if a
  new IDF no longer has them. Measured on a v2 board, full kit (2026-12-28):
  image +7 kB, the same 54 PSRAM pages, internal RAM after boot unchanged; a
  64 GB card with 107 kits mounts 4-bit at 40 MHz, kits load and play, file
  transfer and [USB transfer mode](usb-transfer-mode.md) work, FAT32 cards as
  before. The build prints a warning while the option is on, and the build
  directory remembers it until it is given again as `OFF`.
- **A `-Wl,--wrap` that is no longer called fails nothing by itself.** Seven
  functions of IDF, TinyUSB and LVGL are replaced at link time
  (`main/CMakeLists.txt`: `dcd_event_handler`, `lv_malloc_core`,
  `lv_realloc_core`, `lv_free_core`, `sdmmc_card_init`, `sdmmc_read_sectors`,
  `sdmmc_write_sectors`). The linker redirects only the references it sees:
  after a library update that renames or inlines one, or calls another entry
  point, the image links, boots and passes a boot check with the replacement
  unused. Measured on a v2 board with `dcd_event_handler` unlinked on purpose
  (2026-12-10): every boot marker present, `USB_HOST` reads `detected=none`
  for good. So each wrap counts its calls since boot (`WRAP_STATS`,
  `main/include/wrap_stats.h`) and crosspad-hil's `smoke` fails on a zero;
  a normal boot reads 92 / 18102 / 2659 / 17492 / 1 / 10462 / 0, the write
  wrap moving only once something writes the card. `main/tests/` compares
  the `--wrap=` list with `WRAP_STATS_LIST`, so a new wrap cannot be
  added uncounted. `lv_display_flush_ready` (the flush wait, 2026-12-13)
  came after that boot reading; it counts once a band, every redraw.
- **A `malloc()` over 16 B goes to PSRAM (`CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=16`, ESP-IDF's default).** At 64 every short `std::string` landed in internal RAM: the 205 `KitInfo`s of the kit scan for good, the kit browser's ~470 name and path strings while it was open (~29 kB), Pitch Play's library and take lists after its first visit (~13 kB). Measured 2026-12-12 on dev_1ede (v2, BLACK TESLA loaded, 205 kits on the card), threshold 64 against 16, same tree: internal free at the launcher 53.6 kB against 72.0 kB, with the kit browser open 37.1 kB against 71.5 kB, after a Pitch Play visit 39.2 kB against 71.4 kB; PSRAM free 2.98 MB against 2.95 MB; the kit browser scroll benchmark's render time per refresh unchanged (68-75 ms either way). At 64 the boot's firmware-update check never got WiFi (`wifi_link: not started: internal 17100/27108 B`, `background check skipped: no_mem`); at 16 it connects, reads the catalog and lets go (that visit is the lower `int_min`, ~25 kB, the MEM of a board that booted with credentials). Nothing on the IRAM interrupt paths (`i2s_driver.c`, `bsp_imu.cpp`, `PinSetup.cpp`, `usb_host_profile.cpp`) touches a malloc'd block, and the drivers ask for their DMA memory by capability.
- **A static that only a task touches goes to PSRAM: `EXT_RAM_BSS_ATTR` (in an app or crosspad-gui, the portable `CROSSPAD_GUI_PSRAM_BSS`).** Internal RAM left after boot decides whether WiFi starts at all (`wifi_link` `radio_fits()`: 64996 B with the DMA pool), and statics are paid before any heap. v1.2.0 added 19.5 kB of `.dram0.bss` (`.dram0.data` + `.dram0.bss` + `.iram0.*` + `.noinit`: 236684 B in v1.1.8, 256156 B in v1.2.1, by `xtensa-esp32s3-elf-size -A`) -- the TinyUSB host classes (`_audioh_itf` 4.8 kB with its stream FIFOs), the host audio and mouse buffers, the Arrange and Mixer view state -- and every boot then logged `wifi_link: not started: internal 62803/27108 B, internal with DMA pool 62803/64996 B` (CP0051, 2026-12-21, no card, no kit). Moving the task-only ones (class state, verb reply buffers, rings, LVGL handle tables, the MIDI clock) brought it to 231752 B; two tables allocated at startup (`Row` in the Mixer, the host's CC rules: a `new` over 16 B lands in PSRAM, and unlike the attribute it keeps initialisers) and code out of IRAM that nothing hot runs (`CONFIG_RINGBUF_PLACE_FUNCTIONS_INTO_FLASH`, light sleep's `CONFIG_PM_SLEEP_FUNC_IN_IRAM` / `CONFIG_PM_SLP_IRAM_OPT`, the octal flash driver `CONFIG_SPI_FLASH_SUPPORT_MXIC_OPI_CHIP`) to 218616 B: 98 kB free at the launcher with a kit, 60 kB before. Not `CONFIG_FREERTOS_PLACE_FUNCTIONS_INTO_FLASH`: it frees 10 kB and costs 5-6 % of the UI's drawing and 8 % of the render (`PERF_ALL` in Arrange, 401 -> 439 us a block). crosspad-hil's `smoke` fails when a radio start would leave less than 8 kB. What stays internal: anything an IRAM interrupt or a DMA engine reads (TinyUSB `_epbuf`, I2S and SPI buffers, the LVGL draw buffer), FreeRTOS objects created statically, and `.data` with an initialiser (the attribute covers zero-initialised storage only). Find the next candidates with `nm -S --size-sort -C build_v2/CrossPad.elf` between `0x3FC88000` and `0x3FD00000`.
- **PSRAM, not internal RAM, is what the UI runs out of.** The heap pool is
  6.2 MB. The engines take PSRAM as a kit needs it (64 kB heads, a stream pool that grows with the voices
  playing and shrinks after 4 s of quiet, `engine_arena.cpp` floor 512 kB) --
  ~4.9 MB free at boot, ~4.0 MB with POP_ICONIC loaded. The status bar always
  shows `PS` (free) / `BLK` (largest block). Kit list, LVGL's image cache and
  every app share it with the engines. Three
  rules keep it working: the boot splash is never a decoded picture
  (crosspad-gui `src/components/boot_splash.cpp`: objects and a 6 kB alpha logo compiled in; a
  PNG logo needs a 461 kB decode buffer at a moment ~520 kB are free, and fails
  on every refresh); `LV_CACHE_DEF_SIZE` is
  192 kB (600 kB lets decoded thumbnails eat everything the selector needs —
  `bad_alloc` in the next pitched load, `abort()`, reboot); the kit selector
  is a virtual list (objects only for ±8 rows around the highlight, ~3 kB and
  ~50 allocations per row; 79 kits in a non-virtual list are 237 kB). `LoadMainScreen()` also
  drops the image cache, `lvgl_mem_psram.c` keeps a 64 kB pool of PSRAM only
  LVGL allocates from once PSRAM is gone (≤ 16 kB a block; handed to the
  general heap it would be eaten at once), an LVGL assert is a panic, not
  LVGL's `while(1)` (`main/lvgl_assert/`, `CONFIG_LV_ASSERT_HANDLER_INCLUDE`),
  and the log callback is budgeted to 20 lines/s. Measure
  with `crosspad-hil mem` at the launcher (2026-10-03, kit loaded, BLE on:
  ~275 kB free, largest ~225 kB) and with the Mixer open (~130 kB).
- **The render runs from PSRAM through the I-cache, which both cores share.**
  32 kB of it, not 16 (`CONFIG_ESP32S3_INSTRUCTION_CACHE_32KB` in both
  `sdkconfig.v1` and `sdkconfig.v2`, 2026-10-23):
  sixteen streamed voices in the USB-audio profile went from 844 to 613 us
  average a block, worst 1202 -> 1036, and both cores' idle share from 67/61
  to 79/75 %. The 16 kB of internal RAM it takes were paid by moving tables
  and stacks nothing realtime touches to PSRAM (waveform cache table, OTA
  write buffer, `smpl_pad` and `audio_bg` stacks, launcher icon paths, a verb
  buffer). The render's per-block buffers (`dsp::AlignedVector`: the mixer's
  channel scratch, buses, pads tap) are internal RAM first, allocated for
  registered channels only. Check `MEM` int_min after a boot with WiFi up
  after anything that moves internal RAM.
- **The image size is PSRAM too.** `SPIRAM_FETCH_INSTRUCTIONS` + `SPIRAM_RODATA`
  copy `.flash.text` and `.rodata` into PSRAM at boot (`.ext_ram.dummy`, 64 kB
  pages), so every kB a feature adds to the image is a kB the UI loses: the
  A/B firmware library and the fonts took the launcher from 286 to 76 kB
  free, too little for the explorer and the Sampler. The firmware is
  built `-Os` for that reason, with the hot paths at `-O2` (`main/CMakeLists.txt`):
  LVGL (Settings list 1.91 µs/px against 2.05 at `-O2` everywhere; its themes,
  observer and text entry widgets stay at `-Os`, 2.2 kB) and the USB
  audio path — bridge, UAC, TinyUSB, `crosspad-platform-idf` (but its
  per-file list of non-RT files; the STM MIDI transport is in
  `crosspad-platform-base`), mixer; at `-Os` a UAC2 loopback glitched
  ~10×/s. 256 kB free. Keep `crosspad-core` off that list: it costs a 64 kB
  page (141 kB free), too little for the explorer.
  The image is also built `-fno-ipa-sra` (top-level `CMakeLists.txt`): GCC's
  IPA-SRA gave every file its own copy of small inline functions
  (`std::string::_M_create` 38 times), 29 kB of `.flash.text` and with it a
  64 kB page (2026-11-27, 52 → 51 pages). Every `-O2` path gets `-fipa-sra`
  back (`_hot_flags` in `main/CMakeLists.txt`), so the render's code is what
  was measured; a new `-O2` file takes `${_hot_flags}`, not a bare `-O2`.
  Two library tables are left out of the image because the chip can make them:
  lodepng's 8 kB of CRC tables (`main/lodepng_crc.c` asks the ROM) and
  esp-dsp's 15.9 kB of bit-reversal lists (`BitRevSwaps.hpp`, worked out at
  the first FFT into the same PSRAM the image's copy took).
  The image has no C++ exceptions: their tables were 264 kB of it. `try`,
  `catch` and `throw` do not compile here; code that takes as much as a card
  holds asks `crosspad::heapHasRoom()` first, and `new (std::nothrow)` is
  `crosspad-platform-base/nothrow_new.cpp` (libstdc++'s needs exceptions).
  **CI holds the page count.** `tools/check_image_budget.py --rev v2 --kit full`
  reads the built ELF's section headers and prints the pages (code +
  constants) and how many bytes each is from its next page: one byte of
  `.flash.text` past its boundary moves every constant a page up. The build
  job runs it on every cell and writes the result into the job summary; a kit
  with a baseline in `config/image_budget.json` (only v2 `full`) fails when it
  needs more pages, a community kit is reported and never fails. A pull
  request that needs a page raises the number there and rewrites the one-line
  reason. The same commit has less headroom in CI (IDF 5.5.5, the `full`
  profile) than in a local build (5.5.4, every app checked out), so judge a
  change by the summary of its CI run.
- **LVGL's software blend lives in flash, and only the renderers we draw with
  are built.** `LV_ATTRIBUTE_FAST_MEM_USE_IRAM` put ~68 kB of blend code in
  IRAM, and the AL88/L8/I1 renderers nothing produces cost 41 kB more. Both are
  off in `sdkconfig.v*`, and `sdkconfig.defaults` must never set
  `FAST_MEM_USE_IRAM` again: a sdkconfig generated from it would take it. Together that is
  +67.8 kB internal RAM (launcher 31 → 99 kB) for a 4 % slower Settings scroll.
  RGB888 must stay: with `LV_COLOR_DEPTH=24` LVGL renders every opaque layer
  part in it, and `SCREENSHOT` snapshots it. ARGB8888 must stay too: every PNG
  decodes to it. XRGB8888, the roller, the menu and the grid layout are off
  too (nothing produces or creates them; ~8 kB of image). Measured numbers: the WiFi spec, Revision 2
  (`docs/design/2026-10-02-wifi-on-demand-design.md`).
- **LVGL's flush wait sleeps** (`bsp_flush_wait()`, `crosspad_s3.c`): without a
  `flush_wait_cb` LVGL spins on `disp->flushing` at priority 4 on core 0 for the
  ~3.8 ms each 30-row band takes over the SPI, and a screen redrawn whole every
  frame leaves nothing below it on core 0 any time -- a CDC verb took
  1.4 s. A tick's sleep a poll costs ~0.5 ms a band.
- **LVGL keeps 32 changed areas a frame (`LV_INV_BUF_SIZE`); one more and it
  redraws the whole screen**, 140-150 ms with the Sampler up. A widget made of
  many small objects asks for one redraw around those it changed (crosspad-gui
  `segment_meter.cpp`: a hit after silence lit more than 32 of its segments,
  and every such hit was a full-screen frame; 142 -> 39 ms). And setting a
  style or a text to the value it has redraws the object all the same: a
  screen that repaints itself from its state compares first (crosspad-arrange
  `arrange_seqs.cpp`, 250 -> 130 ms at worst with pads launching sequences).
  `LVGL_SLOW` names both ([hil-testing](hil-testing.md)).
- **Nothing slow on the LVGL thread.** `KitOrchestrator::changeKit()` parses the
  kit off the SD card — inline in the selector's event handler that is
  seconds of frozen UI and a task watchdog — so it runs inside
  `kit_load_task_start(onlyModified, kitId)` with the result handed back through
  atomics and an `lv_timer`; platform follow-up work goes in
  `SamplerAudioCallbacks::onKitLoadFinished`. Anything touching storage belongs
  on that side of the boundary.
