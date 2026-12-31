# Waveshare ESP32-S3-LR1121-OLED-1.54 target — design

## Intent

Run Scheff for Zello on the Waveshare ESP32-S3-LR1121-OLED-1.54 so it works as
a pocket Zello walkie-talkie: a real PTT button, a speaker and two microphones,
and a small OLED that shows the channel, who is talking and the link state.
It is a new board target alongside the T-Deck, Wio Tracker L2, Cardputer-Adv
and the rest; every existing board must build and behave exactly as before.

## Hardware (from Waveshare's docs, board YAML and schematic)

Sources: docs.waveshare.com/ESP32-S3-LR1121-OLED-1.54,
github.com/waveshareteam/esp32-s3-lr1121-oled-1.54 (`docs/hardware.md`,
`firmware/12_factory_demo`, `hardware/schematics/...pdf`).

| Function | Wiring / notes |
|---|---|
| MCU | ESP32-S3R8, 16 MB flash (XM25QH128), 8 MB octal PSRAM, own Wi-Fi |
| I2C (one shared bus) | SDA 13, SCL 14. SSD1309 OLED 0x3C, ES8311 0x18, ES7210 0x40, PCF85063A RTC 0x51, BQ27220 gauge 0x55 |
| OLED | 1.54" SSD1309, 128×64, 1 bpp, I2C at 400 kHz. No touch, no backlight, no reset GPIO (pulled up in hardware), powered by its own 12.5 V boost (AP3012), no power GPIO |
| I2S0 (shared clocks) | MCLK 17, BCLK 18, WS 21, DOUT 16 (→ ES8311), DIN 15 (← ES7210) |
| Speaker | ES8311 DAC → NS4150B amp; amp enable PA_CTRL = GPIO 8, **high = on** |
| Microphones | Two analog mics on ES7210 MIC1 and MIC2. **MIC3 is the speaker output looped back (AEC reference) — never record it as a mic.** MIC4 unused |
| Buttons | BOOT 0, MENU 5, PTT 6: active low, need pull-ups. PWR 4: external pull-up (R66), no internal pull; through Q6 — Waveshare's notes disagree on its polarity (doc: active high, YAML: active low) |
| Power | EC190708 push-button controller: holding PWR 3 s turns the board on/off in hardware. Firmware holds nothing; it can only read PWR as a button |
| Vibration motor | GPIO 9 → MOSFET Q2 (V_PWM), high = on |
| microSD | SDMMC 1-bit: CLK 12, CMD 10, D0 11 |
| LR1121 LoRa | SPI3: SCK 40, MOSI 45, MISO 46, CS 42, BUSY 41, IRQ 38, RST 39 — **unused**; hold CS high |
| RTC | PCF85063A, INT on GPIO 7 — unused (time comes from the network) |
| Console | USB Serial/JTAG (D− 19, D+ 20) |

## Goals

- A new build environment, `waveshare-lr1121`, producing the same release
  artifacts as the other boards (factory image, OTA image, web flasher entry).
- Zello voice both ways: PTT on the PTT button (hold, or tap with `ptt_latch`),
  incoming voice on the speaker.
- A dedicated button-driven OLED UI (below).
- Battery percentage from the BQ27220.
- A short buzz from the vibration motor when someone else starts talking, with a
  new setting to turn it off.
- All typed setup (Wi-Fi, account, token, channels) through the existing setup
  hotspot and web config — there is no keyboard.

## Non-goals

- LoRa / LR1121, BLE, the RTC, on-device text entry or reading text messages,
  echo cancellation using MIC3, light sleep.
- Changing the UI of any other board.

## Anti-goals (failure even if it "works")

- Any existing board loses its saved settings after updating (see Settings).
- The OLED left static for hours (burn-in).
- PWR-button handling that fights the hardware power controller.

## Approaches considered

1. **Dedicated OLED UI on LVGL — chosen.** A new `ui_oled.c` (plus a small
   SSD1309 display backend) replaces the touch UI on this board only. Keeps
   LVGL, `display_lock()`, and the existing `ui.h` contract (`ui_start`,
   `ui_saver_active`, `ui_saver_key`) that `ptt.c`, `app_main.c` and others
   already call.
2. Raw 1 KB framebuffer with a bitmap font — lighter, but a second UI framework
   in the repo and re-implemented text/locking. Rejected.
3. Shrinking the existing touch UI — its smallest layout is 240×135 colour with
   touch and a keyboard; none of its screens work at 128×64 with four buttons.
   Rejected.

The user picked approach 1.

## Design

### Build target

- Kconfig: `ZELLO_BOARD_WAVESHARE_LR1121` ("Waveshare ESP32-S3-LR1121-OLED-1.54"),
  depends on `IDF_TARGET_ESP32S3`.
- `platformio.ini` `[env:waveshare-lr1121]`, `boards/waveshare_lr1121.json`,
  `sdkconfig.pio.waveshare-lr1121.defaults` (selects the board, the OLED fonts),
  16 MB flash and `partitions.csv`, the same USB-Serial/JTAG reset handling as
  the other S3 boards. PSRAM on, so `ZELLO_LOW_MEMORY` stays off.
- Added to `.github/workflows/build.yml`'s matrix, `scripts/build-upload-monitor.sh`
  (`--waveshare-lr1121`), `site/devices.json`, and the README hardware section.

### Board layer (`board.h` / `board.c`)

- Pin table as above, a `#elif CONFIG_ZELLO_BOARD_WAVESHARE_LR1121` block.
- One I2C master bus on 13/14; `board_main_i2c_bus()` and
  `board_codec_i2c_bus()` both return it. The OLED, codecs and gauge share it,
  so all users go through the IDF i2c_master driver (thread-safe per bus).
- `board_audio_power()` drives GPIO 8.
- `board_battery_percent()` reads the BQ27220 state of charge (reuse the
  T-Display-P4 code). Also expose whether it is charging (BQ27220 average
  current > 0) for the OLED's battery icon.
- LR1121 CS (42) driven high, its RST left alone.
- `board_vibrate(level)`: GPIO 9 LEDC PWM pulse (non-blocking, a one-shot
  esp_timer ends it); strengths under "Vibration and its setting".
- microSD as on the Wio Tracker L2 (1-bit), if `sdcard.c` already supports
  SDMMC; otherwise left off (builder's call; note it in the README).
- Buttons: `BOARD_PTT_BUTTON 6` so `ptt.c` works unchanged. MENU, BOOT and PWR
  are read by the OLED UI's input task. PWR's polarity is undocumented (docs
  say active high, Waveshare's YAML says active low), and the user is usually
  still holding PWR when the board boots, so sampling at boot is unreliable.
  Instead (my call): PWR is ignored until its level has been stable for 2 s;
  that level is "released", the opposite is "pressed". Confirm on hardware
  and hard-code once known.

### Audio (`audio.c`)

A new `#elif` block combining what Tab5 and Wio already do: one I2S0 channel
pair in standard (not TDM) stereo mode at `AUDIO_RATE`, MCLK ×256;
ES8311 as DAC only (`ESP_CODEC_DEV_WORK_MODE_DAC`, `pa_pin = -1`, amp via
`board_audio_power()`); ES7210 with `ES7210_SEL_MIC1 | ES7210_SEL_MIC2`
(never MIC3); `AUDIO_STEREO_IO 1` and `MIC_SLOT (-1)` (average both mics,
narrowed later on hardware). Volume curve like the Wio's if the speaker is
quiet at 0 dB.

### Display (`display.c` / `display.h`)

- `DISPLAY_H_RES 128`, `DISPLAY_V_RES 64`.
- SSD1309 through `esp_lcd` over I2C (address 0x3C, 400 kHz, control-phase
  byte, D/C bit offset 6). Use IDF's built-in SSD1306 panel driver with height
  64 if it initialises the SSD1309 correctly; otherwise Waveshare's
  `esp_oled_ssd1309` component. Builder's call, verified on hardware later.
- LVGL display in 1-bit (I1) with one full-screen buffer; the flush callback
  converts LVGL's row-major I1 bitmap to the SSD1309's page/column layout.
- `display_set_brightness()` maps to the SSD1309 contrast register;
  `display_backlight(false)` sends display-off (and on again). Test-pattern
  APIs return `ESP_ERR_NOT_SUPPORTED`.
- Fonts: LVGL's bitmap `unscii_8` and `unscii_16` (crisp at 1 bpp;
  anti-aliased Montserrat is not), enabled in the board's sdkconfig defaults.

### OLED UI (`ui_oled.c`, built instead of `ui*.c` for this board)

Implements `ui.h`. Redraws on `zello_set_changed_cb`, Wi-Fi changes,
`onboard_set_ui_cb`, and a 1 s tick (battery, signal).

**Home** (onboarding complete):

```
┌────────────────────────────┐
│                   ▂▄▆ 87%  │  inverted title bar: Wi-Fi bars, battery (+ charging mark)
│         #MyChannel         │  channel, small (unscii_8), centred
│ ◀ KD8XYZ                   │  big line: who is talking / "TX" / "12 online"
│                            │
│Online · vol 70             │  status: Zello state or last error, volume
└────────────────────────────┘
```

While transmitting the whole screen inverts and shows `TX` large (also
`TX…` while `status.starting`). While receiving, the talker's name; one too long for
the screen scrolls by slowly.

**Setup** (onboarding not complete): the hotspot name and the address to open
in a browser, and which step is next (Wi-Fi / account / channel) — the same
values the existing hotspot flow already uses. Updates as the web config
completes steps.

**Info** (MENU long press, MENU again or 10 s to leave): Wi-Fi SSID, IP
address (the web config's address), firmware version.

**Buttons**

| Button | Short press | Long press (≥ 1 s) |
|---|---|---|
| PTT (6) | hold to talk (`ptt.c`, `ptt_latch` respected) | — |
| MENU (5) | next favourite channel (wraps; if no favourites, the recent list) | Info screen |
| BOOT (0) | volume down 10 % (stops at 0) | screen off / on |
| PWR (4) | volume up 10 % (stops at 100) | nothing (≥ 3 s is the hardware power switch) |

Volume changes are saved with `settings_store("volume", …)` and applied with
`audio_set_volume()`; a short overlay shows the new value.

**Screen off / burn-in** (implements `ui_saver_active()`): the OLED turns off
after 60 s with no button press. Any button press turns it back on. Someone
starting to talk also turns it on, but channel activity only keeps it on for
at most 60 s after that talk burst ends; it never resets the button timer, so
a busy channel cannot keep the OLED lit for hours (my call). The title bar,
channel and status line also shift by 1 px every few minutes (my call, cheap burn-in
insurance). A MENU/BOOT/PWR press that wakes
the screen only wakes it. **PTT is not blocked while the screen is off** (my
call: it is a dedicated talk button, unlike the T-Deck's shared click); it
wakes the screen and talks. `ptt.c` gets a board check so its
`ui_saver_active()` block does not apply on this board.

### Wi-Fi recovery after setup (user's choice: option A, this board only)

Today the setup hotspot only runs until onboarding completes, and this board
has no keyboard to change Wi-Fi. On this board only:

- **Auto fallback:** if station Wi-Fi has had no IP address for 60 s
  continuously (after onboarding), start the setup hotspot alongside the
  station retries. The existing hotspot-stop logic already takes it down once
  an address is obtained. The OLED shows the Setup screen (hotspot name and
  address) while the hotspot is up.
- **Button combo:** holding MENU + BOOT together for 3 s starts the hotspot
  immediately (even while Wi-Fi works) so the user can change networks or
  settings from a phone. It stays up for 10 minutes or until a new Wi-Fi
  network is saved and connected.
- Both paths are guarded by `CONFIG_ZELLO_BOARD_WAVESHARE_LR1121`; other
  boards behave exactly as today.

### Vibration and its setting

- New setting `vibrate` with four values: `off`, `light`, `medium`, `strong`
  (user's request), default `medium`. Key `"vibrate"`, wired everywhere
  `ptt_latch` is: console, web config JSON (audio section), YAML and XML
  backup/restore, the web page (a dropdown shown only when the device reports
  it has a motor), and host tests. Console, JSON and backups use the names;
  NVS stores a u8 (0 off, 1 light, 2 medium, 3 strong). Unknown or
  out-of-range values are rejected on input and read back as the default.
- Strength is set by driving GPIO 9 with LEDC PWM (duty) and by pulse length.
  Starting values, to be tuned on hardware (my call): light 45 % / 100 ms,
  medium 70 % / 150 ms, strong 100 % / 250 ms. Each pulse starts with ~20 ms
  at 100 % so a weak duty still spins the motor up. `board_vibrate(level)`
  takes the level; GPIO 9 is low whenever the motor is idle.
- Stored as its own NVS u8 key **outside** the settings snapshot (see below).
- On this board, when `status.receiving` goes from false to true (someone else
  started talking) and `vibrate` is not `off`: `board_vibrate(level)`. Other boards
  ignore the setting.

### Settings storage (no snapshot change; my call)

The settings snapshot is one blob of `settings_t` checked by exact size, and
`settings_load()` failing is fatal at boot. Growing `settings_t` would mean a
v1→v2 migration, and a later downgrade or OTA rollback (rollback is enabled)
would then boot-loop on the v2 blob. So the snapshot layout stays byte-for-byte
the same: `vibrate` lives outside the snapshotted struct and is read/written as
its own NVS key, defaulting to `medium` when absent. Older firmware simply ignores
the extra key. A host test in `tests/storage` covers: missing key → default
`medium`, store/load round trip of each level, invalid value rejected, and the snapshot size unchanged.

## Verification

- `scripts/build-upload-monitor.sh --waveshare-lr1121 --just-build`, plus all
  existing envs still build.
- Existing host tests (`tests/`) pass; new tests for the `vibrate` key
  (default, round trip, snapshot unchanged) and in web handlers/backup.
- **No flashing** until the user says so; hardware checks (OLED init, which mic
  channel, PWR polarity, volume curve, Wi-Fi fallback, MENU+BOOT combo) happen when the board arrives.

## Left to the builder

- SSD1306-driver vs Waveshare component for the SSD1309.
- Exact layout pixels and font choice between unscii 8/16.
- Whether microSD is wired now.
- Wi-Fi signal-bar thresholds.
