# CLAUDE.md — CrossPad ESP-IDF

## What This Is

CrossPad: ESP32-S3 pad controller. 320x240 LCD, 16 pressure-sensitive RGB pads, rotary encoder, touch, IMU, dual ES8388 audio codecs, DRV2605 haptics, ESP-NOW wireless, USB MIDI+CDC+UAC2, BLE MIDI, UART MIDI through the STM32. ESP-IDF 5.5.x (5.5.4 minimum, CI on v5.5.5; 6.x unsupported), LVGL v9.3, FreeRTOS.

**This repo = platform template.** Full BSP + drivers + crosspad-core + crosspad-gui. Apps are independent modules loaded as git submodules into `main/app/` or `components/crosspad-*/`. Business logic in `crosspad-core` (portable C++ library shared with Arduino repo `ESP32-S3` and `crosspad-pc`) with app build blocks in `crosspad-gui`.

**User documentation is the site, not this file: https://crosspad.app/docs/** —
[Start here](https://crosspad.app/docs/start-here/) (toolchain, board revision,
build, first flash, check), how-tos (`how-to/new-app/`, `install-apps/`,
`publish-app/`, `ota-update/`, `flash-uart/`, `flash-stm32/`, `hil-testing/`,
`debugging/`, `esp-idf-versions/`), [Architecture](https://crosspad.app/docs/concepts/architecture/),
[CLI reference](https://crosspad.app/docs/reference/cli/),
[BSP API](https://crosspad.app/docs/reference/bsp/) (generated from
`components/bsp/crosspad/include/`), [Troubleshooting](https://crosspad.app/docs/troubleshooting/).
`docs/subsystems/*.md` are the maintainers' notes on each subsystem (the site's
Subsystems section is written from them in crosspad-docs, not synced). This file
keeps what a contributor or agent needs on top: architecture, conventions,
gotchas, driving a board.

## Rules

- **Read before modifying.** Always read a file before editing it. Understand existing patterns.
- **Minimize changes.** Only touch what's requested. No drive-by refactors, no bonus docstrings, no "while we're here" improvements.
- **No dead code.** Don't leave commented-out blocks, placeholder TODOs, or unused functions. If something is removed, remove it completely.
- **No ESP-IDF antipatterns.** Static constructors don't work for registration. Never use `__attribute__((constructor))` or static `AppRegistrar` objects. Use `REGISTER_APP` macro only.
- **Portability first.** Apps must depend on crosspad-core interfaces (`IEventBus`, `IPadLogicHandler`, `IKeyValueStore`, etc.), never on ESP-IDF APIs directly. This ensures they compile on both ESP-IDF and Arduino.
- **LVGL thread safety.** All LVGL mutations from non-LVGL tasks must go through `IGuiPlatform::postToGui()` / `lv_async_call_locked()` (raw `lv_async_call()` is itself not thread-safe). Deletion via `lv_obj_delete_async()`. Lock with `lvgl_port_lock(timeout_ms)` / `lvgl_port_unlock()`. A pad-logic callback or an event-bus handler must never block on the LVGL lock (the LVGL thread may be waiting for it) — post GUI work with `IGuiPlatform::postToGui()` / `lv_async_call_locked()`, which never make the caller wait.
- **Long-term solutions over quick hacks.** Even if it means more initial work (event system > raw callbacks, REGISTER_APP > manual wiring).
- **Build verification.** After code changes, build to confirm. Known harmless warnings: ArduinoJson deprecations (`DynamicJsonDocument`, `createNestedObject`). CI runs `tools/check_sdkconfig.py` (the Kconfig values a measured budget depends on, reasons in `config/sdkconfig_invariants.json`) and `tools/check_conventions.py` (the rules here a compiler does not check) before anything compiles.
- **Prove firmware changes on the board.** There are no unit tests here: a firmware change is done when it was flashed and a HIL scenario passed on a real board (`smoke` at least, plus the one for the area touched). With the crosspad MCP server connected, build, flash and test through its tools (`crosspad_build`, `crosspad_flash`, `crosspad_hil_run`; map in Driving Your Board), not through the shell.
- **This file stays short.** A subsystem's facts, numbers and verbs go in its page in docs/subsystems/; here it gets one row in Subsystems, and a line elsewhere only for a rule or a trap that holds across subsystems.
- **Docs move with the code.** A change in subsystem behaviour updates its page in docs/subsystems/ in the same PR; a change that breaks a docs page (command, output, path) opens an issue in CrossPad/crosspad-docs.

## Build Environment

Toolchain, board revision, build and flash, step by step with expected output:
[Start here](https://crosspad.app/docs/start-here/),
[Flash over UART](https://crosspad.app/docs/how-to/flash-uart/),
[OTA update](https://crosspad.app/docs/how-to/ota-update/); every `idf.py`
extension and `tools/*.py` flag: [CLI reference](https://crosspad.app/docs/reference/cli/).
What an agent must keep in mind on top:

- **No single `sdkconfig`.** Every build names a revision:
  `idf.py -B build_v2 -DSDKCONFIG=sdkconfig.v2 build` (v1: `build_v1` /
  `sdkconfig.v1`). A bare `idf.py build` is a CMake `FATAL_ERROR` naming both;
  `idf.py board` shows which revision applies (Hardware Revisions below).
- **`idf.py -B build_<rev> fullclean` is required after adding app
  directories.** An incremental build won't discover them (CMake `file(GLOB)`
  runs at configure time only).
- **OTA for iteration:** `python3 tools/ota_flash.py` (CDC `0x303A:0x3456`, no
  bootloader mode) takes `build_<rev>` of the board it flashes, refuses another
  revision's image, and needs `--board v1|v2` for a board whose revision it
  cannot read. With a board on USB prefer `tools/bench.py flash` (Driving Your Board).
- **UART flash port** on v2 is the STM32 bridge VCP `0483:5740` (`-p <PORT>`,
  esptool's auto-reset drives EN/IO0 through it), which also carries the
  console. `tools/requestBootloader.py --method cdc,midi` (ROM download mode
  over SysEx or CDC) is for v1 boards, whose STM firmware does not drive EN/IO0,
  and as a fallback.
- **Assets:** `python3 tools/fs_transfer.py assets` reflashes the whole
  `assets` partition (icons, on-device docs, bundled STM32 image) — app OTA does
  not touch it. Same tool does `push`/`pull`/`ls`/`rm` on `/assets`, `/spiflash`
  and `/sdcard`. See [docs/subsystems/file-transfer.md](docs/subsystems/file-transfer.md).
- **Factory provisioning:** `python3 tools/factory_provision.py` — flash over UART, `smoke`, `APP_VERSIONS`, writes `factory/<serial>.log`, exit 0/1/2 like `crosspad-hil`.

> **Windows + Git Bash (MSYS2):** ESP-IDF rejects MSYS shells. Wrap commands through `cmd.exe` with `set MSYSTEM=&& set PYTHONIOENCODING=utf-8&&` before calling `export.bat`.

## Architecture Map

```
main/
├── main.cpp              ← app_main(), hardware init, FreeRTOS tasks
├── display.h             ← LVGL task, crosspad-gui bootstrap, app registry init
├── include/gui.h         ← InitializeAppRegistry(), AddApps(), LoadMainScreen()
├── gui/
│   ├── gui.cpp           ← Launcher UI, app lifecycle management
│   └── ota_overlay.cpp   ← OTA progress UI
├── app/
│   ├── CMakeLists.txt    ← Auto-discovers main/app/*/CMakeLists.txt, generates build_<rev>/app_registry_init.cpp (core cmake/crosspad_app_registry.cmake)
│   ├── example/          ← Template app (copy this for new apps; off by default)
│   ├── settings/         ← Settings app (7 categories: display/audio/pads/vibration/connectivity/midi/system)
│   └── update/           ← Firmware app: A/B slot switch, SD-card firmware library, OTA
├── ota_cdc.cpp           ← OTA-over-CDC protocol handler
├── midiCallbacks.cpp     ← MIDI event routing
└── usb_*.c/.cpp          ← TinyUSB descriptors and audio bridge

components/
├── crosspad-core/        ← [SUBMODULE] Portable C++ business logic. ZERO platform code.
│   ├── include/crosspad/
│   │   ├── app/          ← AppRegistry, AppEntry, REGISTER_APP macro
│   │   ├── event/        ← IEventBus, EventTypes, EventData
│   │   ├── pad/          ← PadManager, PadLedController, PadAnimator, IPadLogicHandler
│   │   ├── settings/     ← CrosspadSettings, IKeyValueStore
│   │   ├── stm32/        ← Stm32Manager, Stm32CommandSender
│   │   └── platform/     ← IClock, ILedStrip, IMidiOutput, IStm32Transport
│   └── src/              ← Implementation files
├── crosspad-gui/         ← [SUBMODULE] LVGL UI framework (AppBase CRTP, launcher, styles)
├── crosspad-platform-idf/ ← ESP-IDF adapters: EspClock, EspLedStrip, EspMidiOutput, CrosspadPlatform
├── bsp/crosspad/         ← Hardware BSP: display, audio, I2C, IMU, SD, touch, perf monitor
├── stm32_hal/            ← STM32 co-processor bridge: UART HAL, C bridge, MIDI transport
└── (other: midi libs, lsm6dso, ArduinoJson, lcd_touch, nvs, usb_device_uac, etc.)
```

## Init Flow (runtime)

1. `app_main()` → BSP hardware init, WiFi/ESP-NOW, USB TinyUSB, NVS
2. `CrosspadPlatform_Init(settings, status)` → Creates all crosspad-core singletons
3. LVGL FreeRTOS task starts → `setupLVGL()` → `crosspad_gui::bootstrap()` → `InitializeAppRegistry()` → `AddApps()` → `LoadMainScreen()`
4. User opens an app from the home screen -- the pad map (its pad, or More on pad 8; the default), the icon grid or the list, Settings → Display → Home screen (`CrosspadSettings::launcherStyle`, NVS `cfg_display/home_view`) -- → `app->start(container)` → `create_()` factory builds UI → `show_()` callback. With the pad map as home, MODE brings the map up over any app; with the grid or the list, MODE goes home. On the map the pads are buttons: a finger picks an app, plays nothing and is not recorded; a pattern and a host's MIDI keep sounding through the logic under it (`IPadLogicHandler::buttonsOnly()`, core 2.7.0).
5. User closes the app (power click without a `setOnBack` handler, or the app's own close) → `app->destroyAppAsync()` → `destroyApp()` → `destroy_()` callback → the home screen again (rebuilt in a style changed meanwhile)

## Singletons (available after CrosspadPlatform_Init)

```cpp
crosspad::IEventBus&         bus     = crosspad::getEventBus();
crosspad::PadManager&        pads    = crosspad::getPadManager();
crosspad::PadLedController&  leds    = crosspad::getPadLedController();
crosspad::PadAnimator&       anim    = crosspad::getPadAnimator();
crosspad::Stm32Manager&      stm32   = crosspad::getStm32Manager();
crosspad::IClock&            clock   = crosspad::getClock();
crosspad::ILedStrip&         strip   = crosspad::getLedStrip();
crosspad::IMidiOutput&       midi    = crosspad::getMidiOutput();
crosspad::CrosspadSettings*  cfg     = crosspad::CrosspadSettings::getInstance();
```

## Creating a New App

Step by step, with the expected output: [Create a new app](https://crosspad.app/docs/how-to/new-app/)
(`idf.py app-new --app <id> --name "<Name>"`, then `fullclean` + build, OTA,
`fs_transfer.py assets` for the icon); `--private` (also creates the GitHub
repo and installs it back as a submodule; `--public` likewise) and the other flags:
[CLI reference](https://crosspad.app/docs/reference/cli/); publishing:
[Publish an app](https://crosspad.app/docs/how-to/publish-app/). In the TUI:
`idf.py app-manage` → [4] Developer tools → New app.

`app-new` renders the template from [CrossPad/crosspad-apps](https://github.com/CrossPad/crosspad-apps)
(fetched anonymously, `gh` only as a fallback) into `components/crosspad-<id>/`
(pad handler, LVGL buttons, slider, animation timer, `REGISTER_APP_PL`). The
manual path is the same shape, in `main/app/<id>/` with a `CMakeLists.txt` that
only does `set(MY_APP_SOURCES "app/my_app/my_app.cpp")` — **no `PARENT_SCOPE`**,
the parent collects it. `main/app/example/` is the in-tree reference. An app
kept in its own repo can also be added by hand —
`git submodule add <url> main/app/<id>`, then `fullclean` + build — and runs on
the Arduino platform too if it depends only on crosspad-core interfaces.

The skeleton every LVGL app follows:

```cpp
class MyPadLogic : public crosspad::IPadLogicHandler { /* onPadPress/onPadRelease… */ };
static std::shared_ptr<MyPadLogic> s_padLogic;
static lv_group_t* s_group = nullptr;

lv_obj_t* lv_CreateMyApp(lv_obj_t* parent, App* a) {
    lv_obj_t* c = lv_obj_create(parent);                     // root, 100 % x 100 %
    if (lv_indev_t* enc = crosspad_gui::getGuiPlatform().getNavigationEncoder()) { // null on a platform without an encoder
        s_group = lv_group_create(); lv_indev_set_group(enc, s_group);
    }
    if (!s_padLogic) {                                       // register once; activation is
        s_padLogic = std::make_shared<MyPadLogic>();         // framework-owned (push/pop on
        crosspad::getPadManager().registerPadLogic("MyApp", s_padLogic); // start/destroy)
    }
    return c;                                                // no setOnHide: it is never called
}
void lv_MyApp_destroy(lv_obj_t* app) {
    if (s_group) { lv_group_delete_deferred(s_group); s_group = nullptr; }  // framework restores the encoder group
    // root is null when the app's screen was already wiped: free what is ours, delete nothing.
    if (app) lv_obj_delete_async(app);                       // never lv_obj_delete() here
}
REGISTER_APP_PL(MyApp, nullptr, "play.png", lv_CreateMyApp, lv_MyApp_destroy,
                nullptr, nullptr, nullptr, 0, "MyApp")
```

Rules baked into that skeleton: do **not** call `setActivePadLogic()` when the
app declares a `padLogicName` (AppBase pushes on `start()`, pops on
`destroyApp()`); the framework restores the encoder group after destroy (`onHide` is never called), so delete your own group with `lv_group_delete_deferred()` and nothing more; ship
the icon as `assets/<name>.png` in the app (staged by `main/collect_assets.cmake`
— an icon that exists only in another repo is a blank tile); and
**`idf.py fullclean` is mandatory** for a new app directory, `idf.py build`
alone will not discover it.

## REGISTER_APP Macro

```cpp
REGISTER_APP(appName, logicFunc, iconPath, createLVGL, destroyLVGL, initSimple, refreshFunc, cleanupFunc, priority)
```

| Param | Type | Description |
|-------|------|-------------|
| `appName` | identifier | Stringified as display name, suffixed as `_register_<name>_app()` |
| `logicFunc` | `void(*)(App*)` | Discarded by the macro. Pass `nullptr`. |
| `iconPath` | `const char*` | Icon filename (resolved via LittleFS `A:` prefix) |
| `createLVGL` | `lv_obj_t*(*)(lv_obj_t*, App*)` | Factory — builds UI, returns root widget |
| `destroyLVGL` | `void(*)(lv_obj_t*)` | Teardown — free your resources, then `if (app) lv_obj_delete_async(app)` |
| `initSimple` | `void(*)()` | Discarded by the macro. Pass `nullptr`. |
| `refreshFunc` | `void(*)()` | Discarded by the macro. Pass `nullptr`. |
| `cleanupFunc` | `void(*)()` | Discarded by the macro. Pass `nullptr`. |
| `priority` | `int` | Higher = more preferred for auto-selection. 0 = normal. |

**Declarative pad logic:**
```cpp
REGISTER_APP_PL(appName, logicFunc, iconPath, createLVGL, destroyLVGL, initSimple, refreshFunc, cleanupFunc, priority, padLogicName)
```
`padLogicName` names an `IPadLogicHandler` the app registers via `registerPadLogic()` in `createFn`. Activation is framework-owned: `AppBase::start()` calls `pushPadLogic(padLogicName)` and `destroyApp()` calls `popPadLogic()` before teardown — apps declaring `padLogicName` must NOT call `setActivePadLogic()` themselves. Pass `nullptr` for `padLogicName` (or use plain `REGISTER_APP`) for apps that manage pad logic manually.

## Event System

Subscribe/post via `crosspad::getEventBus()`:

```cpp
auto& bus = crosspad::getEventBus();

// Subscribe
auto handle = bus.subscribe(crosspad::EventType::PadPressed,
    [](const void* data, crosspad::EventType type, void* ctx) {
        auto* d = static_cast<const crosspad::PadPressedData*>(data);
        ESP_LOGI("APP", "Pad %d pressed vel=%d", d->padIdx, d->velocity);
    }, this);

// Post (async, thread-safe)
bus.postNoteOn(channel, note, velocity, crosspad::EventSource::App);
bus.postPadPressed(padIdx, true, velocity, crosspad::EventSource::App);

// Unsubscribe
bus.unsubscribe(handle);
```

**Event types:** `NoteOn`, `NoteOff`, `PadPressed`, `PadReleased`, `AppChanged`, `TempoChanged`, `LiveModeChanged`, `GuiUpdateRequired`, `SamplePlayback`, `MotionGesture` (tap, double tap, free fall, wake-up, orientation, still — posted from the IMU, `MotionGestureData`)

**Event sources:** `PadManager`, `MidiInput`, `Cli`, `App`, `AppOther`, `System`, `Gui`, `SequencerCallback`, `SequencerInput`, `SamplePlayback`, `Imu`

## Pad Logic Handlers

Custom per-app pad behavior:

```cpp
class MyPadLogic : public crosspad::IPadLogicHandler {
    void onActivate(crosspad::PadManager& pm) override { /* set pad colors */ }
    void onDeactivate(crosspad::PadManager& pm) override { /* clear */ }
    void onPadPress(crosspad::PadManager& pm, uint8_t padIdx, uint8_t velocity) override { /* handle */ }
    void onPadRelease(crosspad::PadManager& pm, uint8_t padIdx) override { /* handle */ }
    void onPadPressure(crosspad::PadManager& pm, uint8_t padIdx, uint8_t pressure) override { /* aftertouch */ }
};

// Register once in createFn. With REGISTER_APP_PL/REGISTER_LVGL_APP_PAD, that's
// it — AppBase activates/restores it via pushPadLogic()/popPadLogic() on
// start()/destroyApp(). Only call setActivePadLogic() manually for plain
// REGISTER_APP apps that don't declare a padLogicName.
crosspad::getPadManager().registerPadLogic("MyApp", &myHandler);
crosspad::getPadManager().setActivePadLogic("MyApp");   // onShow (manual pattern only)
crosspad::getPadManager().setActivePadLogic("");          // destroyFn (manual pattern only; onHide is never called)
```

## App Lifecycle (LVGL variant)

The order the code actually runs (`AppBase`, `AppOrchestrator`):

```
register   _register_<App>_app() from AppRegistry_InitAll()   ← REGISTER_APP / REGISTER_APP_PL
populate   one App per entry (defaultAppFactory), setPadLogicName(entry.padLogic)
start      user selects the app (MODE → More on the board; the PC also has a launcher grid)
  ├── encoder group snapshot (priorEncoderGroup_)
  ├── createFn(parent, app)   → builds the LVGL widget tree, returns root
  ├── show_ callback          ← setOnShow set inside createFn runs right here
  └── pushPadLogic(padLogicName) → handler onActivate()   (REGISTER_APP_PL only)
back       power button short click → setOnBack fn (true = consumed, false = framework closes the app)
close      app->destroyAppAsync()  → deferred through lv_async_call → destroyApp()
  ├── popPadLogic() → handler onDeactivate(), previous/base logic comes back
  ├── destroyFn(root)         ← delete timers/subscriptions/group, end with `if (root) lv_obj_delete_async(root)`
  └── encoder group restored (restoreEncoderGroup)
```

**Key points for createFn / destroyFn:**
- Self-close with `destroyAppAsync()`, never `destroyApp()` from an event callback (it deletes the tree the event belongs to).
- Create the app's own encoder `lv_group` in createFn (take the indev from `getGuiPlatform().getNavigationEncoder()`, null on a platform without an encoder); delete it in destroyFn with `lv_group_delete_deferred()`. The framework restores the previous encoder group after destroyFn, so the app does not snapshot or restore it.
- (SDK 2.0; harmless on 1.x) destroyFn may be called with `root == nullptr`, synchronously, from `LV_EVENT_DELETE`, when the app's tree was already deleted by someone else (e.g. `lv_obj_clean` when the screen is rebuilt). It must still free its own resources (timers, subscriptions, groups, transport claims, back tokens, dialogs) and delete no object of the app's tree; on 1.x it is never called with null.
- `setOnShow` is called once, right after createFn; there is nothing to resume.

**Not driven on the firmware:** `IApp` hooks (`onAppInit` / `onAppDeinit` / `onAppUpdate` / `onAppActivated`), `pause()`/`setOnHide` and `AppChanged` are not driven on the firmware. Nothing calls `pause()`, so `hide_` never fires, not even before destroy. The `logicFunc`, `initSimple`, `refresh` and `cleanup` arguments of `REGISTER_APP` are discarded by the macro.

**`started_` is honest even when someone else deletes the root.** A root can be
freed outside `destroyApp()` — e.g. `lv_obj_clean()` during a launcher rebuild
tearing down an overlay that never became `runningApp_`, such as a gate started
from the pre-launch hook (left alone, `started_` stays `true` with a dangling
root and every later `start()` is refused with "App already started" until
reboot). `AppBase` hooks `LV_EVENT_DELETE` on the
root: a deletion that didn't come from `destroyApp()` rolls the app back to
not-started, balances `popPadLogic()` and calls the app's destroy function
with `nullptr` (from inside the deletion, children still alive): timers,
subscriptions and groups go, nothing is deleted -- so a destroy function
deletes its root only when it gets one, and never `lv_obj_delete_async()`s
a widget inside its own tree. `destroyApp()` removes the hook
before its own async delete, so a restart that races the pending delete
doesn't roll back the fresh instance. Consequence for app authors: an overlay
started from a pre-launch hook never stays "started" against a tree LVGL
already tore down.

## Submodule Workflow

The two framework submodules (every app under `components/crosspad-*/` is a submodule too, see App package manager in Subsystems):

| Submodule | Location in repo | Purpose |
|-----------|-----------------|---------|
| **crosspad-core** | `components/crosspad-core/` | Portable C++ business logic (shared with Arduino + PC) |
| **crosspad-gui** | `components/crosspad-gui/` | LVGL UI framework (shared with Arduino) |

**Updating submodules after upstream changes:**
```bash
cd components/crosspad-core
git fetch origin && git checkout origin/main
cd ../..
git add components/crosspad-core
```

**Push the submodule commit before the commit that points at it.** A gitlink
to a commit that is only on your machine fails CI's checkout (`not our ref`).
`tools/submodules_pushed.py` asks GitHub for every gitlink: CI's `matrix` job
runs it first and names the submodule, the commit and the push that fixes it;
the `pre-push` hook in `tools/githooks/` (the build sets `core.hooksPath` on a
clone without one) refuses such a push locally (`--no-verify` skips it).

**Arduino counterpart repo** (`ESP32-S3`) shares crosspad-core and uses Arduino adapters in `lib/crosspad_lib/src/platform/`.

### Submodule version gate

Both submodules carry a semver triple (`crosspad/CrosspadCoreVersion.hpp`,
`crosspad-gui/CrosspadGuiVersion.hpp`). Exact pairing -- a consumer declares the
triple it was written against and includes `crosspad/RequireVersion.hpp`
(major mismatch `#error`, minor/patch drift `#warning`; update the triple only
after building *and running* against the new version, never to silence the
warning) -- is how crosspad-gui pairs with core. **This firmware does not pair
exactly: it declares floors** (next bullet), so never re-add exact pins here.

- This firmware declares **floors** in `main/include/crosspad_deps.h`: another
  MAJOR or anything below is an `#error`, anything above builds quietly (the
  bump bot moves core/gui to what the apps' `requires` need and cannot edit
  code). The ranges themselves are checked by `tools/deps_resolve.py check` in
  every official build cell. crosspad-gui declares the core it needs in
  `CrosspadGuiVersion.hpp` (`CROSSPAD_GUI_REQUIRES_CORE_*`, exact pairing) and
  in `library.json` `dependencies` (the range the resolver reads).
- Bump rules: MAJOR when an interface a consumer implements or calls changes
  shape, MINOR when something is added, PATCH for fixes.
- Runtime: `crosspad_deps_check_runtime()` (after `bsp_stm32_init()`) logs the
  *linked* core/gui versions against the headers — stale objects the
  preprocessor cannot see — and the STM32 protocol against
  `STM32_PROTO_VERSION`. `APP_VERSIONS` over CDC ends with a
  `LIBVER: core=… gui=… stm_proto=have/want` line, `!` after anything that
  does not match; Settings → Info shows the same.
- The STM32 register map has one copy, `crosspad/stm32/reg_map.h` in core;
  `stm32_hal/include/stm32_reg_map.h` only includes it.

## Code Patterns

```cpp
// Logging
static const char* TAG = "MyModule";
ESP_LOGI(TAG, "Info: %d", value);
ESP_LOGW(TAG, "Warning");
ESP_LOGE(TAG, "Error");

// LVGL from non-LVGL task (thread-safe, never makes the caller wait)
crosspad_gui::getGuiPlatform().postToGui([](void* data) {
    lv_label_set_text(label, "Updated");
}, nullptr);

// LVGL mutex (when calling LVGL API from non-LVGL task)
if (lvgl_port_lock(3000)) {
    lv_label_set_text(label, "Updated");
    lvgl_port_unlock();
}

// Safe object deletion
lv_obj_delete_async(obj);  // NEVER lv_obj_delete() from callbacks

// Hardware access — always through BSP, never direct registers
bsp_display_brightness_set(80);
bsp_i2s_es8388_start(BSP_I2S_INTERFACE_0);

// Periodic housekeeping — a bsp_worker job, not a task of its own.
// Short, non-blocking body; return 0 to keep the period or a new period_ms
// (backoff). No flash writes (PSRAM stack); long work spawns a one-shot task.
static uint32_t my_job(void*) { /* … */ return 0; }
bsp_worker_job_t* job = bsp_worker_add("my_job", 50, my_job, nullptr);
bsp_worker_remove(job);   // returns once the job is not executing
```

`WORKER` over CDC lists every job with `runs`, `last_us`, `max_us`, `overruns`
— a `max_us` near the period means the body belongs in a task after all.
Design: `docs/design/2026-09-10-bsp-worker-design.md`.

## Hardware Quick Reference

| Component | Chip/Interface | Notes |
|-----------|---------------|-------|
| SoC | ESP32-S3, dual Xtensa, 240MHz | 8MB PSRAM (OCT), 16MB Flash |
| Display | ILI9341, 320x240, SPI | ST7789 controller variant |
| Touch | FT6x36, I2C | Capacitive |
| Audio | 2x ES8388, I2S0 (master) + I2S1 (slave) | 44.1 kHz stereo (engine rate from Settings → Audio; kits are 44.1 k and the engine does not resample), anti-pop sequences |
| IMU | ST LSM6DS3TR-C (WHO_AM_I 0x6A), I2C, own driver (`bsp_imu.cpp`, bits from ST's `lsm6ds3tr-c_reg.h`) | gyro 52 Hz, accel 416 Hz with LPF2 ODR/50, BDU; single tap/free fall/wake-up/6D recognised in the part (`bsp_imu_set_event_callback`, `IMU_THS`, raw `IMU_REG`/`IMU_REGW`), **double taps paired in the driver** (two knocks within 500 ms, 150 ms to settle — the part's own double-tap machine answered a hand on this case unpredictably, whatever DUR/QUIET were); **the wake-up threshold must stay above the tap threshold (125 mg default) and the sources must not be latched, or no tap arrives at all**; a pad hit shakes the case like a knock, so `main.cpp` drops tap gestures for 400 ms after every `PadPressed`; gestures reach apps as `EventType::MotionGesture` on the event bus, not through any IMU call; gyro sleep only in LIGHT sleep, where motion wakes the board (`REG_CMD_USER_ACTIVITY`); the `imu` task wakes on the gyro data-ready pulse on INT2 (v2 GPIO 48, attached after `bsp_display_start()`), reads 0x1B..0x2D in one burst, Kalman on the ESP; polls where `BSP_HAS_IMU_INT2` is 0 |
| LEDs | WS2812B, 16 addressable | One per pad, via RMT |
| Pads | 16 capacitive, pressure-sensitive | Via STM32 co-processor (UART SYSEX). `index = row * 4 + column`, **row 0 is the bottom row**, so pads 0..3 are the bottom row left to right and the printed label is index + 1. Order proven by photograph and disputed by the two DAW host scripts: [docs/subsystems/pad-grid-order.md](docs/subsystems/pad-grid-order.md) |
| Encoder | Rotary + momentary switch | GPIO, LVGL input device |
| SD Card | SDMMC | 4-bit bus |
| Haptics | DRV2605 | Vibration motor driver, probed and started by `CrosspadPlatform_StartVibration()` |
| Wireless | ESP-NOW, WiFi, BLE | The S3 has no Bluetooth Classic — no A2DP/SPP, BLE only |
| USB | MIDI + CDC + UAC2 (TinyUSB) | CDC profile VID 0x303A, PID 0x3456; MIDI+UAC2 profile PID 0x3457 (no CDC) |
| MIDI | USB, BLE, UART (via the STM32) | |
| Storage | SD card (FAT), LittleFS `assets`, FAT `storage` | Partitions: `partitions_16mb.csv` |
| Co-processor | STM32 | UART (+ I2C at 0x42 on v2), pad scanning + charger management |
| Battery | Li-Ion, 4000 mAh | From the old README's spec table; not readable from code |

BSP API reference: https://crosspad.app/docs/reference/bsp/ (generated from `components/bsp/crosspad/include/`)
Audio codec details: `components/bsp/crosspad/AUDIO_ES8388.md`
Performance monitoring: `components/bsp/crosspad/PERFMON.md`
Hardware revisions: `components/bsp/crosspad/README.md#hardware-revisions`
Schematic: in the Arduino repo (`CrossPad/ESP32-S3`) under `docs/sch_cp.pdf`

## Hardware Revisions

CrossPad has multiple PCB revisions. The active one is selected at **build time**
via Kconfig (`CONFIG_BSP_BOARD_REV_V1` / `CONFIG_BSP_BOARD_REV_V2`). One firmware
binary per revision — no runtime probe.

**Which revision to build/flash is decided by `tools/crosspad_board.py`, not by
memory.** Order: `--board v1|v2` explicit → the connected board (hardware
revision from the STM bridge `bcdDevice` = `0x3000 | BCD(PCB)`, else firmware
revision from the ESP `bcdDevice` = `0x0500 | rev<<4 | profile`) → `"board"` in
`crosspad.local.json` → none (non-interactive callers exit 2). `idf.py board`
shows the decision and its source, `idf.py board --set v2` remembers one. CP
Tools, bench.py, ota_flash.py, factory_provision.py and crosspad-mcp all go
through this resolver, and `ota_flash.py` refuses an image built for another
revision than a connected board. Full design:
[docs/design/2026-09-14-board-selection-design.md](docs/design/2026-09-14-board-selection-design.md).

- **Pinout headers:** `components/bsp/crosspad/include/pinout/pinout_v*.h`. Each
  revision has its own header with all GPIOs and capability flags
  (`BSP_HAS_STM32_I2C`, `BSP_HAS_EEPROM`, `BSP_HAS_JACK_ADC`, `BSP_HAS_BACK_COVER_DETECT`, …).
- **Selector:** `components/bsp/crosspad/include/crosspad_s3.h` — single
  `#if defined(CONFIG_BSP_BOARD_REV_V*)` chain picks the right pinout header.
  **Never add `#ifdef CONFIG_BSP_BOARD_REV_*` anywhere else in the codebase.**
  Branch on `BSP_HAS_*` capability macros instead so consumers stay
  rev-agnostic.
- **Pins missing on a rev** are defined as `GPIO_NUM_NC`, not `#undef`-ed —
  capability flags derive automatically (`BSP_HAS_JACK_ADC = (ADC_PIN != GPIO_NUM_NC)`).
- **Per-revision build dirs** `build_v1` / `build_v2` (each with its
  `sdkconfig.v*`, see Build Environment) avoid a full reconfigure when
  switching; `build_*/` is gitignored so they cohabit. PCB r16/r19 = v1,
  PCB r20 = v2.
- **Adding a new rev:** copy `pinout_v2.h` → `pinout_v3.h`, add Kconfig choice
  entry + matching `BSP_BOARD_REV_STR` default, add `#elif` branch in
  `crosspad_s3.h`. Full procedure: `components/bsp/crosspad/README.md#adding-a-new-revision`.
- **`sdkconfig.v1`/`sdkconfig.v2` are regenerated with the local IDF (5.5.4),
  not CI's** — CI builds the matrix inside `ghcr.io/crosspad/crosspad-ci:v5.5.5-1`
  (ESP-IDF v5.5.5, `tools/ci/`), a patch-level difference. `v1` also builds without a flash core dump
  (`ESP_COREDUMP_ENABLE_TO_FLASH` off); `reset_log.cpp` guards the
  `esp_core_dump_get_summary()` path behind `RSTLOG_COREDUMP` so it still
  builds — `COREDUMP_INFO` just answers "none" on v1. CI builds **v2 only**
  (`-B build_$rev -DSDKCONFIG=sdkconfig.$rev`; v1 cells are off by default --
  a manual run with input `revs: v1,v2` still builds it, `tools/ci_matrix.py --revs`) on
  `main`. **Optional self-hosted runner:** `tools/ci_runner.py install`
  + `service` registers a machine as a self-hosted runner; `on`/`off` flips
  the repo variable `CI_RUNNER` the workflow reads (`off` before that machine
  goes down -- GitHub never falls back to a hosted runner). **CI image:** every
  job runs in `ghcr.io/crosspad/crosspad-ci:<IDF>-<rev>` (`tools/ci/Dockerfile`,
  published from main by `ci-image.yml`), the image the other CrossPad repos'
  CI uses too; a change to `tools/ci/` bumps `CI_IMAGE_REV`, then each consumer
  moves its pin (tag@digest, from the publish job's summary) in a commit of
  its own. The `release` and Pages jobs stay on GitHub's runner (secrets) --
  unless the repo variable `CI_SECRETS_RUNNER=self-hosted` is set, only while
  GitHub's hosted runners cannot start jobs.

## Subsystems

Each subsystem has a page that is its source of truth. **Read the page before you change the subsystem**; the last column is only what bites someone who has not.

| Subsystem | Page | Before you touch it |
|---|---|---|
| Encoder navigation | [encoder-navigation](docs/subsystems/encoder-navigation.md) | A fast turn steps x2/x4/x8; a control with its own FINE/FAST sets `crosspad_gui::kOwnEncoderSteps`. |
| Power button, back, top bar | [power-button](docs/subsystems/power-button.md) | Click = one step back, hold 0.5 s = drawer. An app with levels calls `a->setOnBack(fn)`; an overlay uses `ui_back_push()` / `ui_back_remove()`. **Never restore a saved encoder group unguarded** — `lv_indev_restore_group()`. HIL: `PWR_GESTURE CLICK|HOLD`. |
| ULP RISC-V coprocessor | [ulp-coprocessor](docs/subsystems/ulp-coprocessor.md) | **Do not take GPIO 8 into the RTC mux** (breaks SD reads). `ulp` in REQUIRES; `BSP_HAS_*` needs a runtime `if`. Check with `ULP` over CDC. |
| App package manager | [app-manager](docs/subsystems/app-manager.md) | Apps are submodules under `components/crosspad-*/`, managed by `idf.py app-*` / `idf.py app-manage`. After `app-install`/`app-remove`: `fullclean` + build. Nothing destructive runs over local work. |
| Audio routing, USB audio | [audio-routing](docs/subsystems/audio-routing.md) | **MIDI+UAC2 is the default USB profile and has no CDC.** The RT task is the only I2S writer and reader. A DAC→ADC bus preset monitored by a DAW closes an analog loop. A new preset = enum + `k_presets` row + `kRoutePresetOptions`, in step. |
| Audio engine rate | [audio-engine-rate](docs/subsystems/audio-engine-rate.md) | 44.1 kHz by default. I2S0 RX is initialised before TX, and MCLK is bound back to the RX divider after the TX init. |
| FX Pad (the fxpad kit) | [fx-pad](docs/subsystems/fx-pad.md) | `-DCROSSPAD_FW_KIT=fxpad`. One FX insert bus in the mixer (`IFxBus`); no buffer is cleared on the render thread. |
| Beat Flow (the beatflow kit) | [beatflow](docs/subsystems/beatflow.md) | `-DCROSSPAD_FW_KIT=beatflow`, its own `-B build_v2_beatflow`. OTA from inside it replaces the full firmware: go back first (power, TAK). |
| CrossPad Synth (the synth kit) | [synth-kit](docs/subsystems/synth-kit.md) | `-DCROSSPAD_FW_KIT=synth`, its own `-B build_v2_synth`. Four synths, one open at a time: a closed one gives its memory back (`unload()` after `detach()`), or the next has none. |
| BLE MIDI, SysEx companion control | [ble-midi](docs/subsystems/ble-midi.md) | BLE costs ~30–60 kB of internal RAM while running: check `MEM` / `MEM_BLOCKS`. BLE carries MIDI only; the companion verbs ride USB SysEx `0x1F`, without files or OTA. |
| WiFi, network mode | [wifi](docs/subsystems/wifi.md) | On demand through a lease (`wifi_link_acquire/release`); one task makes every `esp_wifi_*` call. Refused with a Sampler kit loaded (`no_mem`) → network mode. **Credentials come from the environment, never a repo.** |
| Saved secrets (WiFi, account token) | [secret-storage](docs/subsystems/secret-storage.md) | Through `seal_nvs_*` only, never `nvs_set_blob`. Official and own firmware have separate records; no image is ever refused. **Burning a seal key is irreversible and a person's decision.** `SEAL` over CDC. |
| Pitched instrument, engine arena | [pitched-instrument](docs/subsystems/pitched-instrument.md) | The engines take turns owning one PSRAM arena under `EngineArenaOwner` (taken before the native `LoaderLock`); a bank from before a reset forgets its blocks, never frees them. |
| Kit types, Recorder, Slicer | [sample-tools](docs/subsystems/sample-tools.md) | PERF / DRUMS / SLICE / PITCH are filed by folder (core `KitFolders`); voice caps 12 (drums), 1 (slice), 4 (pitch). |
| Sampler engines | [sampler-engine](docs/subsystems/sampler-engine.md) | The native engine plays every kit; the prebuilt streamer exists only with `CONFIG_CROSSPAD_SAMPLER_MARCEL=y`. Every teardown goes through `io_quiesce()`. |
| Changing kits while playing | [kit-swap](docs/subsystems/kit-swap.md) | The loader is one long-lived worker; a task created `WithCaps` is deleted `WithCaps`; the SDMMC cannot DMA to or from PSRAM. Test: `crosspad-hil run kit_churn`, `kit_swap_audio`. |
| Audio song, Arrange, Sequencer | [audio-song](docs/subsystems/audio-song.md) | Every card operation is a request to the `song_io` worker, which alone frees the rings. Kit tracks take turns on one kits' engine. `ASONG` / `SONG` over CDC; `crosspad-hil run song_bounce`. |
| DAW Control | [daw-control](docs/subsystems/daw-control.md) | The firmware knows no DAW: one SysEx protocol `F0 7D 1E`, the scripts live in the app repo. FL under Wine has its own traps. |
| Browser twin, live stage | [twin-protocol](docs/subsystems/twin-protocol.md) | A twin is only right when built from the sources the board was flashed from. A new `TWIN_STATE` field goes at the end, within the 470-byte line. |
| MIDI clock | [midi-clock](docs/subsystems/midi-clock.md) | Follows a USB host's clock, generates its own after 1 s without one; never sends it back to the host. `CLOCK_STATUS`. |
| TRS MIDI | [trs-midi](docs/subsystems/trs-midi.md) | The STM owns both jacks. Loop test: `crosspad-hil run midi_trs_loop`. |
| USB host port (r21: mouse, keyboard, pad keys, a second CrossPad) | [usb-host-port](docs/subsystems/usb-host-port.md) | The STM drives the device and sends the ESP SysEx (0x23..0x27); the ESP never talks USB to it. The keyboard's pad block plays only outside a text field. |
| STM32 in-field update | [stm32-update](docs/subsystems/stm32-update.md) | The bundle travels in the `assets` partition, which OTA does not touch (`tools/fs_transfer.py assets`). `STM_FW_INFO`, `STM_FW_UPDATE`. |
| Firmware library, A/B slots | [firmware-library](docs/subsystems/firmware-library.md) | The image's own `CPFI` descriptor is the authority, not a `manifest.json`. Installing writes only the non-running slot. `FW_SLOTS|FW_LIST|FW_INSTALL|FW_SWITCH|FW_CONFIRM`. |
| Launcher partition, who runs after a reset | [boot-handover](docs/subsystems/boot-handover.md) | Behind `-DCROSSPAD_LAUNCHER_HANDOVER=ON`, off in releases. Never add the launcher row to `partitions_16mb.csv`. Decisions live in `components/boot_handover/src/logic.cpp`: change them with their host tests. |
| Firmware updates, signing, CI kits | [firmware-updates](docs/subsystems/firmware-updates.md) | **The signing key is only in the Actions secret `FW_SIGNING_KEY`, set by a maintainer; no agent or tool ever touches it.** Tag rule: a `-` = beta, at most 23 characters with the `v`. |
| Firmware app (Store, Updates) | [firmware-app](docs/subsystems/firmware-app.md) | The views are crosspad-gui's and reach the board only through `IFwViewService`. Check the text headroom (`ext_ram.dummy`, `.flash.text`) after adding code. `SCREENSHOT` cannot capture cards. |
| USB transfer mode | [usb-transfer-mode](docs/subsystems/usb-transfer-mode.md) | A boot mode with no engine and no second FAT writer. The `tud_msc_*` callbacks are ours; the PID stays `0x3456`. Eject with `Drive.Eject`, not `udisksctl power-off`. |
| Assets and file transfer over CDC | [file-transfer](docs/subsystems/file-transfer.md) | Filesystem work runs on `fx_worker` (internal stack: `FS_ERR no_worker` under BLE, `BLE_STOP` first). Chunk size 4096 on both ends, fixed. |
| Fonts, UTF-8 file names | [fonts](docs/subsystems/fonts.md) | Montserrat is replaced under LVGL's own symbol names (Latin-1 + Latin Extended-A), so no app picks a special font. FATFS speaks UTF-8. |
| Host MIDI in | [midi-input](docs/subsystems/midi-input.md) | What every incoming message does; the chart is `midi-implementation-chart.md`, the SysEx surface `surface-sysex.md`. |
| Pad grid order | [pad-grid-order](docs/subsystems/pad-grid-order.md) | `index = row * 4 + column`, row 0 is the bottom row. |
| HIL testing | [hil-testing](docs/subsystems/hil-testing.md) | The sections Driving Your Board and Hardware-in-the-loop Testing below. |

## Driving Your Board (start here before any device work)

**With the crosspad MCP server connected, use its tools first** (crosspad-mcp
11 lists every tool at start). They take the bench lease other sessions
respect, return parsed results instead of console text, and say what to
check next. The shell commands further down are for a session without the
server and for the jobs no tool does.

| Job | crosspad MCP tool | Shell fallback |
|---|---|---|
| What is connected, what is wrong | `crosspad_devices`, `crosspad_doctor` | `bench.py check` |
| The board's state in one call | `crosspad_snapshot` | several CDC verbs |
| Build | `crosspad_build platform=idf` | `idf.py -B build_v2 -DSDKCONFIG=sdkconfig.v2 build` |
| Flash | `crosspad_bench_claim`, then `crosspad_flash target=esp transport=ota` | `bench.py flash` |
| Prove a change on hardware | `crosspad_hil_run scenario=smoke` (`action=list` for the catalog), poll with `crosspad_task` | `bench.py test smoke`, `crosspad-hil run` |
| A CDC verb, the console, the screen | `crosspad_cdc`, `crosspad_console`, `crosspad_ui` | `bench.py hil` |
| USB profile, audio route | `crosspad_usb_mode`, `crosspad_audio_route` | `bench.py ready` |

Shell only: `bench.py recover` (UART reflash), `bench.py flash --pr N` /
`--image DIR` (trial builds). `bench.py test` prepares the board (CDC
profile, MICS route, a kit) before each scenario and `crosspad_hil_run` does
not: a scenario that exits 2 with "seed kit" needs a kit loaded first
(`KIT_LOAD` over `crosspad_cdc`, or `bench.py ready`).

`python3 tools/bench.py` is the entry point from a shell: it checks and prepares the board
connected over USB, so the traps below are handled for you.

```bash
python3 tools/bench.py check              # what is wrong + the command that fixes it
python3 tools/bench.py ready              # CDC profile, MICS route, a kit loaded
python3 tools/bench.py flash [--assets]   # flash the NEWEST build, prove it landed
python3 tools/bench.py flash --pr 28      # a trial build: the image CI built for PR #28
python3 tools/bench.py test smoke ...     # scenarios, with the flags each one needs
python3 tools/bench.py recover            # UART-reflash via the STM bridge (no CDC left)
python3 tools/bench.py hil <args>         # raw crosspad-hil, venv resolved for you
```

Exit codes match crosspad-hil: **0** fine, **1** the firmware is at fault, **2**
the test setup is. A trial build (`--pr N`, or `--image DIR` for a dir holding
`CrossPad.bin`) is a pull request's `build-<rev>-full` artifact, kept 3 days
(`gh run rerun` brings it back), downloaded to `.crosspad/trial/`; the OTA writes
the slot that was not running, so `bench.py hil cdc FW_SWITCH` goes back to what
ran before. `test` re-prepares the board before *each* scenario, because a
scenario that resets the board (smoke does) leaves it with no kit loaded and the
next one then fails as a setup problem instead of telling you anything.

| Trap | What you see | Why |
|---|---|---|
| `python` is not installed | `python: no such file or directory` | many Linux systems ship only `python3` — every doc here says `python3` |
| `crosspad-hil` is not on PATH | `command not found` | it lives in its repo's venv; use `bench.py hil` |
| Board in the MIDI+UAC2 profile | every verb "no reply", board looks dead | that profile is the **default** and has **no CDC endpoint**; `bench.py ready` switches back over SysEx, and the switch persists |
| Flashed, nothing changed | smoke passes, the change is absent | the image came from another build dir than `build_<rev>/`, or it rolled back because the board was reset inside its ~10 s trial window (an OTA over CDC is a trial boot — `bench.py flash` waits for the confirm and compares `APP_SHA` against `sha256sum build_<rev>/CrossPad.elf`, which `LIBVER` alone cannot do). Always confirm `LIBVER:` after OTA and `FS_LIST /assets` after assets |
| Icon/asset unchanged after OTA | old file still listed | OTA never touches the assets partition — `bench.py flash --assets` |
| Flashed a v1 image on a v2 board | reboots every ~19.5 s, CDC enumerates and never answers | hardware and image revision differ; `bench.py check` says MISMATCH, `bench.py recover --build build_v2` fixes it |
| OTA hangs: `expected OTA_READY, got: ''` and every verb unanswered after | the board logs `OTA started`, the host never sees the reply | the crosspad-hil MIDI hub keeps the CDC port open 5 s after each verb it carries and its reader takes `OTA_READY`; `ota_flash.py` takes the hub's exclusive op (run it with crosspad-hil's python, as `bench.py flash` does). The board is then in a half-open OTA session: `crosspad-hil console --reset` (no other console reader on the STM VCP, or the reset silently fails) |
| Scenario exits 2 with "seed kit" | setup problem, not firmware | no kit loaded; `bench.py ready` |
| `KIT_LIST` times out right after boot | "device is talking but never answered" | the boot scan holds the kit vector; retry, it is not a hang |
| Every audio test fails on good hardware | e.g. `audio_loopback` 227/227 | a DAC→ADC preset (`SPEAKER_BUS`/`HEADPHONE_BUS`) rails on codec 1. It lasts only until the next boot — every boot applies `SAMPLER` — so a reboot clears it; without one, `bench.py ready` puts MICS back |
| `TASKS` answers only `OK` | no table on CDC | it prints CPU-time stats to the **STM console**, and never stack sizes |
| `ble_midi` reports ENV | "bleak is not installed" | host-side package missing — that is not "BLE off" |
| Capture says "recorded through PipeWire" | audio scores drift late in a long take | another client (e.g. a DAW) holds the sound card, so the take runs on PipeWire's clock (~0.1 s per 16 s); it is healthy, but measure silence at the start of the take, not the end |
| Board has no CDC and no window to OTA into | every verb "no reply", `usb_mode=unknown` | firmware panicking before USB is up; `bench.py recover` UART-reflashes through the STM bridge (DTR/RTS there reach EN and GPIO0) and rewrites `ota_data_initial` so boot stops picking the bad slot |
| A line comes back as an echo | the board repeats what it was sent | on purpose: the dispatcher waits for LF (a host may split one write into two USB packets; Web Serial does) and echoes every line it does not handle, ending the echo with CRLF so it never glues onto the next reply, so a mistyped or truncated command shows itself |
| `usb-mode set default` (or `bench.py ready`, `ota_flash.py`) times out at 45 s and the board shows "USB serial mode?" | the USB serial guard is on (the default): a host's SysEx request for the CDC profile waits for Allow on the encoder | `USB_GUARD 0` over CDC once (persisted) on a development board; a user's board keeps it on. The prompt cannot be pressed from the host — `ENC_*` over SysEx answers `ERR guard_prompt_active` while it is up |
| `udisksctl power-off` on the transfer-mode drive takes the whole board off USB | every verb "no reply", `usb_mode=unknown`, the STM bridge VCP still there | that call removes the USB *device*, and the CDC port goes with it. `crosspad-hil console --reset` reboots the ESP and it re-enumerates; eject with the UDisks2 `Drive.Eject` method instead (a SCSI START STOP UNIT — the board stays on USB). See [docs/subsystems/usb-transfer-mode.md](docs/subsystems/usb-transfer-mode.md) |
| Browser companion (Web Serial) says "The device has been lost" on connect | Chrome/Chromium opens the port, then the first read fails; hil talks to the same port fine | a tty keeps its termios across reopen; pyserial-style `VMIN=0` left behind makes `poll()` always readable and `read()` return 0 bytes, which Chromium maps to device-lost. `stty -F /dev/ttyACMx min 1` or replug; hil's `RawTty.close()` restores `VMIN=1`, `bench.py check` reports it. Same family: Chromium leaves `PARMRK` set, which doubles every 0xFF byte for a reader that does not clear it (an `fs_transfer` pull then comes back too long, with a garbage trailer); hil's `RawTty` clears it |

Two test-setup facts that are **not** firmware bugs: kit loads under play
are slow — `kit_churn` needs `--load-timeout 30`, which `bench.py test` adds
for you — and `back_churn` takes ~5 min a round with today's thirteen
launcher targets (40 min for the release gate's eight; crosspad-hil #18 sized
the gate's budget to that). A card with a bad DAT3 contact runs on the
1-bit bus; the boot's mount line says which width it got:
`SD Card mounted successfully at /sdcard (4-bit, 40000 kHz)` (`USB_MSC` has
`width= freq=` too). A failed 4-bit mount is retried 4-bit at 20 MHz at boot,
then 1-bit -- a second 4-bit attempt more than a cure: the usual failure is the
SSR read at 400 kHz, before the clock is raised, so 20 MHz helps only a card
marginal at 40 (that attempt logs `sdmmc_sd` at W, so the failing step shows).
The hotplug probe makes the two quick attempts only, and once on 1-bit the
card stays there until a restart; `USB_MSC` says which.

## Hardware-in-the-loop Testing

Host tests cover what needs no board, and CI runs them in the `host-tests`
job: `main/tests/` (Catch2 under AddressSanitizer: the CDC text goldens of
`main/hil_text.cpp`, CDC line framing, the display-lock forwarder, the NVS
write queue and more) and `tools/tests/` (pytest: the Python tools and the
workflow files).

```bash
cmake -S main/tests -B main/tests/build && cmake --build main/tests/build
ctest --test-dir main/tests/build --output-on-failure
python3 -m pytest -q tools/tests
```

Everything else is tested on a real board: the suite is
[**crosspad-hil**](https://github.com/CrossPad/crosspad-hil) (pip package: library
+ CLI + daemon); exit **0** passed, **1** firmware
failed, **2** setup problem (host, cable, board state). Install: `pip install -r tools/requirements-hil.txt`
(the `git+https` form; not on PyPI yet) or `pip install -e "../crosspad-hil[all]"` from
a checkout. User walkthrough: [Test on hardware](https://crosspad.app/docs/how-to/hil-testing/).

```bash
python3 tools/bench.py test smoke         # preferred: prepares the board first
crosspad-hil run smoke                    # after every flash
crosspad-hil run app_churn --rounds 10    # app lifecycle leaks/crashes
crosspad-hil run back_churn               # multi-level back gesture, pads played in the Sampler
crosspad-hil run kit_churn --rapid 0.4    # kit swaps while pads fire
crosspad-hil run fs_transfer              # CDC file transfer + framing
crosspad-hil run release_gate             # the whole chain, one report
python3 tools/hil_perf_song.py            # A Drums+Slice+audio, B Pitch+audio, C all four at once: built, played, render judged
python3 tools/hil_stress_song.py --rounds 10   # PERF_ALL played under kit swaps and song switches: heap, resets, leaks (--listen: speakers on)
python3 tools/hil_torture_song.py --actions 250 # every Arrange action at random (--seed): tracks, takes, chords, storms, blocks, FX, freeze/bounce, kit swaps, reopen
python3 tools/hil_track_capacity.py            # a song built track by track to 8, played with chords at each count: what is safe
python3 tools/hil_track_transitions.py --tracks 5   # kit loads, ARM, TRACKKIT, edits, PUNCH under a playing song: underruns, card time by task
python3 tools/hil_touch_in_splash.py [--gesture swipe]   # a reset, then a contact while the boot splash plays: no panic, the screen comes up
python3 tools/hil_seq_halve_playing.py [--rounds 24]     # the current scene halved while it plays, playhead past the new end: no burst of notes, same beat
```

Device side of the command set: `main/hil_control.cpp` (add verbs there, or in the
subsystem's `main/*_verbs.cpp` it calls); the
state of the verbs the simulator answers too comes from crosspad-core
`crosspad/control/`, their CDC text from `main/hil_text.cpp` (host goldens in
`main/tests/`); host side: `crosspad_hil/verbs.py` + `knowledge/cdc.yaml`. No finger needed:
`TOUCH_DRAG x1 y1 x2 y2 ms [rest_ms] [hold_ms]` / `TOUCH_TAP x y [hold_ms]` play a synthetic
contact through the panel's read path (`main/touch_trace.cpp`; the indev is in
LVGL's event mode, so a timer reads it while one plays; `hold_ms` is a long press
before the drag), `TOAST text` shows a toast (wrap, time on screen), and `TOPBAR` says what
the top row, the drawer, the encoder and the last swipe did. `UI_TREE` lists every
visible widget with its text, rectangle and `hit` (a finger on its middle reaches
it, not something drawn over it): crosspad-hil `ui.py` finds a control by what it
says and taps it, so a scenario presses the buttons a player presses
(`studio_session`). Multi-line replies carry a
`NAME:` prefix per row — the reader drops unprefixed rows.

Traps: control is the CrossPad CDC (`0x303A`), console
is the STM bridge VCP (`0x0483:5740`) and **opening it with DTR/RTS asserted
reboots the ESP**; `PAD_PRESS` answers `OK` like `KIT_LOAD` does, so ask a state
verb instead; no CDC at all in the USB-audio profile; `ENC_GROUP` before driving
the UI; nothing that blocks belongs on the prio-1 drain loop (`CDC_STATS
maxcmd_us/maxgap_us` tells which wait made a reply late — and when both are
small yet nothing answers, the loop is starved of CPU by something at a higher
priority on core 0: `LVGL_STATS render_us` first); `app_queue` drops are
counted, not logged per drop. Pad storms come from the STM (`STM_VPAD`), not
`PAD_PRESS`; a reboot leaves a trace in `RESET_LOG` / `COREDUMP_INFO`. The
RT mixer runs in every USB profile (host playback and UAC capture go through
it); only `AUDIO_TASKS 0` / SysEx `1D 06 00` parks it -- silence both ways --
and the next USB mode switch resumes it.
All of it, with the measurements: [docs/subsystems/hil-testing.md](docs/subsystems/hil-testing.md).

## Build Gotchas

- **~1950 compilation units** — full build takes minutes. Use OTA flash for iteration.
- **`idf.py -B build_v2 fullclean`** (the revision's build dir) required after new app directories or CMakeLists.txt changes.
- **LittleFS venv mismatch:** If `build_<rev>/littlefs_py_venv/` was built with a different Python version, you get "circular import". Fix: delete `build_<rev>/littlefs_py_venv/` and rebuild.
- **WHOLE_ARCHIVE** is set on main component — required for REGISTER_APP functions to survive linking.
- **CMake variable scoping:** App `set(SOURCES ...)` must NOT use `PARENT_SCOPE`. Parent CMake auto-collects.
- **Compile definitions must be set BEFORE `project()`.** ESP-IDF adds every component as a subdirectory from inside `project()`, and directory compile properties only propagate into subdirectories created afterwards. `add_compile_definitions()` after `project()` reaches a few late targets in `compile_commands.json` and no component source, so a definition set there silently does nothing. Kconfig is not parsed that early, so anything revision-dependent reads the `sdkconfig` file directly.
- **A checked-in `sdkconfig.v*` wins over `sdkconfig.defaults` for every key it holds**, a `choice` included; a line in `sdkconfig.defaults` only takes effect for a key the revision file lacks. To change a value, change `sdkconfig.v*` and `sdkconfig.defaults` together: `python3 tools/sdkconfig_drift.py` (CI, `matrix` job) lists every key where they differ, deliberate ones are in `config/sdkconfig_drift_allow.json`. LVGL's allocator choice differs per revision (v2 `CUSTOM`, v1 `CLIB`), which is why it goes to PSRAM through `-Wl,--wrap` in `main/CMakeLists.txt` and not through the choice: never remove that wrap; verify the allocator with `crosspad-hil mem --blocks`.
- **A `-Wl,--wrap` that is no longer called fails nothing by itself.** Each wrap counts its calls (`WRAP_STATS`, `main/include/wrap_stats.h`) and `smoke` fails on a zero; a new `--wrap=` in `main/CMakeLists.txt` gets an entry in `WRAP_STATS_LIST` (`main/tests/` fails until it does).
- **PSRAM, not internal RAM, is what the UI runs out of** (a 6.2 MB pool the engines, the kit list, LVGL's image cache and every app share; the status bar shows `PS` / `BLK`). Three rules: the boot splash is never a decoded picture, `LV_CACHE_DEF_SIZE` stays 192 kB, the kit selector is a virtual list. An LVGL assert is a panic. Measure with `crosspad-hil mem` at the launcher and with the Mixer open.
- **The I-cache is 32 kB** (`CONFIG_ESP32S3_INSTRUCTION_CACHE_32KB` in both `sdkconfig.v*`), paid for with 16 kB of internal RAM. Check `MEM` int_min after a boot with WiFi up after anything that moves internal RAM.
- **The image size is PSRAM too** (`.flash.text` and `.rodata` are copied there at boot, in 64 kB pages). The image is built `-Os` and `-fno-ipa-sra`; a hot path takes `${_hot_flags}` in `main/CMakeLists.txt`, never a bare `-O2`, and `crosspad-core` stays off that list. CI fails the v2 `full` kit on a page over `config/image_budget.json` and prints the headroom to the next page in every build's summary (`tools/check_image_budget.py`; CI's headroom, not a local build's, decides).
- **LVGL's software blend lives in flash, and only the renderers we draw with are built.** `LV_ATTRIBUTE_FAST_MEM_USE_IRAM` must stay off in `sdkconfig.v*` and never be set in `sdkconfig.defaults` (~68 kB of internal RAM in any sdkconfig generated from it). RGB888 and ARGB8888 must stay on.
- **LVGL's flush wait sleeps** (`bsp_flush_wait()`, `crosspad_s3.c`). Without it LVGL spins at priority 4 on core 0 and a CDC verb took 1.4 s.
- **Nothing slow on the LVGL thread.** Anything touching storage runs on a worker (`kit_load_task_start()` for a kit), its result handed back through atomics and an `lv_timer`.
- **Tests:** host tests in `main/tests/` (Catch2) and `tools/tests/` (pytest)
  need no board (commands under Hardware-in-the-loop Testing); what the board
  does is proven by `crosspad-hil run <scenario>` against real hardware (see
  [docs/subsystems/hil-testing.md](docs/subsystems/hil-testing.md)). No linting configured.

The measurements behind each memory rule: [docs/subsystems/build-and-memory.md](docs/subsystems/build-and-memory.md).

## API Documentation (Doxygen)

`doxygen` in the repo root writes browsable HTML to `docs/doxygen/html/` (open
`index.html`) for `main/` and `components/crosspad-platform-idf/` — dark theme,
sidebar, hyperlinked source. `.github/workflows/docs.yml` publishes it to
GitHub Pages (https://crosspad.github.io/platform-idf/) on every push to `main`
that touches those paths. crosspad-core and crosspad-gui have their own
Doxyfiles: run `doxygen` in each submodule root. The BSP is not in this
Doxyfile; its reference is generated on the docs site.

## CrossPad Manifesto

Write once, run everywhere; platform repos thin, shared repos thick; hardware is
software you can touch; small team, big surface area; open by default;
documentation ships with the code. Full text: [docs/MANIFESTO.md](docs/MANIFESTO.md).

## Key Paths

| What | Path |
|------|------|
| BSP API (headers; reference generated at https://crosspad.app/docs/reference/bsp/) | `components/bsp/crosspad/include/` |
| Component dependencies and versions (LVGL, TinyUSB, ArduinoJson, littlefs, esp-now, …) | `main/idf_component.yml`, `components/bsp/crosspad/idf_component.yml` |
| Architecture / pipeline diagrams (components and data flow; notes, MIDI and apps end to end) | `docs/architecture.html`, `docs/pipeline.html` |
| Doxygen config / Pages workflow | `Doxyfile`, `.github/workflows/docs.yml` |
| Audio codec docs | `components/bsp/crosspad/AUDIO_ES8388.md` |
| Performance monitor docs | `components/bsp/crosspad/PERFMON.md` |
| Example app (template) | `main/app/example/` |
| Settings app | `main/app/settings/` |
| Platform adapters | `components/crosspad-platform-idf/` |
| LVGL→PSRAM allocator wrap | `main/lvgl_mem_psram.c` |
| Audio task creation | `main/audio/audio_task.cpp` |
| Factory provisioning | `tools/factory_provision.py` |
| Auto-generated registry | `build_<rev>/app_registry_init.cpp` (one per build dir, so kits never share it) |
| Bench entry point (check / ready / flash / test) | `tools/bench.py` |
| Board revision resolver (`idf.py board`) | `tools/crosspad_board.py` |
| HIL command set (device side) | `main/hil_control.cpp` |
| Mixer engine (render, sends, renderTap; host tests over the scalar and the esp-dsp path) | `components/crosspad-mixer/src/AudioMixerEngine.cpp`, `components/crosspad-mixer/tests/` — in the mixer: `cmake -S tests -B tests/build && cmake --build tests/build && ctest --test-dir tests/build` |
| Browser flasher (ESP OTA / ESP ROM / STM DFU) | `tools/webflasher/index.html` |
| HIL suite (host side) | `crosspad-hil` package; `tools/hil_*.py` are shims |
| Partition table | `partitions_16mb.csv` |
| Subsystem deep-dives (source of truth for the summaries above) | `docs/subsystems/*.md`, `docs/MANIFESTO.md` |
| SDK config defaults | `sdkconfig.defaults` |
