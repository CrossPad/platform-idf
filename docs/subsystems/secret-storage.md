# Saved secrets (WiFi networks, account token)

> Source of truth for this subsystem. `CLAUDE.md` holds one pointer row for it; when behaviour changes, update this file.

## In short

Two NVS records hold secrets: the saved WiFi networks (`wifi/nets`) and the
crosspad.app account link (`cpacct`: `token`, `name`). On a board with a
**seal key** in eFuse they are encrypted, with one key for official firmware and
another for any other firmware. Each sees its own records only; **both run, and
both find their records again after every switch**. A board without a seal key
works as it always did: records in clear, shared by both slots. No board has a
seal key unless someone burns one ("Giving a board a seal key").

`SEAL` over CDC answers `SEAL: official`, `SEAL: own` or `SEAL: plain`.

Code: `bootloader_components/seal_gate/` (the gate), `components/crosspad-seal/`
(the records; `seal_format.h` is the contract between the gate, the firmware and
the tools), `tools/fw_sign.py` (`sign_image`, `image-class`). Users:
`components/crosspad-net/wifi_creds.cpp`, `main/cp_account.cpp`.

## What a user sees

| | Board with a seal key | Board without |
|---|---|---|
| Switch between official and own firmware | works, nothing asked, nothing erased | the same |
| WiFi networks, account link | entered once in official and once in own firmware, then kept by each | shared |
| Any other setting, kits, songs | shared, not touched by this | the same |
| Factory reset, `WIFI_FORGET_ALL` | erases the records of both | erases them |

"Official" is an image that carries our signature: a release's kits of tier
`official`. A local build, a CI trial build and a community kit are "own"; all
of them share the "own" records.

Pairing the board from an own firmware makes the server issue a new token, and
the official one's stops working (crosspad.app keeps one token a board): pair
again there.

## How it works

1. **The bootloader loads an image** and checks its SHA-256, as always. An image
   is never refused by the gate.
2. **The gate** (`__wrap_bootloader_load_image`) looks for a 72-byte trailer
   right after the image: ECDSA P-256 over
   `SHA-256("CrossPad image 1" || the image's SHA-256)`, checked against the
   public keys of `components/crosspad-fw/fw_sign_pubkey.h`, the ones that verify packages.
3. **It derives one key**: `HMAC-SHA256(seal key, label)`, with the label of the
   image's class. The HMAC peripheral does it from a read-protected eFuse block,
   so no software ever holds the seal key. A key software can read is not used.
4. **It closes the HMAC peripheral** to both cores (permission control, locked),
   so the firmware cannot ask it for the other class's key. The next restart
   opens it again for the gate.
5. **It hands the key over** in 48 bytes of RTC memory
   (`CONFIG_BOOTLOADER_CUSTOM_RESERVE_RTC`). `seal_init()`, early in
   `app_main()`, takes it into internal RAM and clears that memory.

A record is `version | nonce (12) | ciphertext | tag (16)`, AES-256-GCM with a
fresh random nonce a write; the namespace and the record's name are
authenticated. The name says the class: `nets.o` / `nets.u`, `token.o` /
`token.u`; a plain board keeps `nets` and `token`. A record that does not open
reads as absent.

A restart by software clears the key and the secrets in RAM first
(`seal_wipe_on_restart()`), so the next firmware does not find them there. After
a panic no handler runs.

**IDF's reserved RTC block must be valid before the hand-over.** After a power-on
it is not, and the bootloader clears the whole block *after* the image is loaded,
the key included. A zeroed block counts as invalid too, so the gate counts the
boot itself (`bootloader_common_update_rtc_retain_mem(NULL, true)`). Without it
the first boot after every power-on would be `plain`.

**The launcher** reads the same Wi-Fi records: its image is signed like an
official kit's, it reserves the same RTC memory and calls `seal_init()` first.
The bootloader is always the one of the kits' build; the one `launcher/` builds
beside its image has no gate and is never flashed.

## What it covers

- A copy of the flash gives no WiFi password and no token.
- Any firmware that uses this code, or NVS directly, reads the records of its own
  class only.
- **It is not a boundary against firmware written to get around it.** An own
  firmware has the whole chip, the bootloader's flash included; that is what an
  open device means. Do not put a secret here that must hold against its owner.
- **Firmware from before this page** knows neither key. On a board with a seal
  key it finds no network and no account, and what is entered there it saves in
  clear, as `nets` and `token`. This firmware does not read those records; a
  factory reset or `SETTINGS_RESET` erases them.
- Encrypted records say nothing about old plain ones: NVS keeps erased entries in
  flash until it reuses the page. Erase the `nvs` partition when a used board
  gets a seal key.

## Giving a board a seal key

A factory step, **irreversible** (an eFuse block is written once), one random key
a board, kept nowhere. No script here does it, `factory_provision.py` included.
The bootloader with the gate has to be on the board first: OTA does not update
the bootloader, `tools/bench.py recover` and `factory_provision.py` do (UART).

```bash
head -c 32 /dev/urandom > seal.key
python3 -m espefuse --chip esp32s3 --port <PORT> burn_key BLOCK_KEY0 seal.key HMAC_UP
shred -u seal.key
```

`burn_key` read-protects the block by default; leave it that way. Afterwards
`SEAL` must answer `own` on a local build and `official` on a release.

## Signing

`tools/make_fw_package.py` signs `CrossPad.bin` before its hash goes into the
manifest, when it signs a kit of tier `official`; `tools/ci_release_assets.py`
refuses to publish an official kit whose image no key in the header verifies, and
the release's plain `CrossPad-<tag>-<rev>.bin` is the same signed file. What a
board will say about an image:

```bash
python3 tools/fw_sign.py image-class components/crosspad-fw/fw_sign_pubkey.h CrossPad.bin   # official | own
```

**Key rotation:** the bootloader holds the public keys it was built with. An
image signed with a key a board's bootloader does not know runs as `own`, with
the `own` records. Boards with a seal key need a bootloader that knows the new
key before a release is signed with it.

## Tests

```bash
python3 components/crosspad-seal/test_apps/seal_qemu/run.py   # ~1 min, needs qemu-xtensa
```

The real gate and the real record code in Espressif's QEMU, with an emulated
eFuse and a throwaway release key: a signed and an unsigned image start each
other from a power-on on, each finds its own record, neither opens the other's; a
foreign signature is `own`; no seal key, or a readable one, is `plain`. The
signature code: `tools/tests/test_fw_sign.py`.

QEMU has no permission control. Measured on a v2 board (PCB 2.1, 2026-12-28, a
probe run from RAM): with the gate's settings the peripheral answers neither core
(core 0's access ends in a bus error), the settings cannot be changed back once
locked, a reset of core 1 alone, which every ESP-IDF start does, leaves the lock
on, and `esp_restart()`'s reset takes it off. The bootloader and the firmware
were run on the same board without a seal key: `SEAL: plain`, the WiFi network
saved before was joined, smoke passed. **No board has run with a seal key yet.**
