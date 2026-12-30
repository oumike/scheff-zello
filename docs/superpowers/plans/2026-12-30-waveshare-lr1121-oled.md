# Waveshare ESP32-S3-LR1121-OLED-1.54 Target Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** A `waveshare-lr1121` firmware env that runs Scheff for Zello on the Waveshare ESP32-S3-LR1121-OLED-1.54 with a 128×64 OLED button UI, receive vibration (off/light/medium/strong) and a keyboard-free way back to Wi-Fi setup.

**Architecture:** A new `CONFIG_ZELLO_BOARD_WAVESHARE_LR1121` board block in the existing per-board files (board, audio, display). The touch UI sources are replaced, for this board only, by `ui_oled.c`, which implements `ui.h`. Its timing rules (button presses, PWR polarity, screen timeout, Wi-Fi fallback, MENU+BOOT combo) live in a pure-C `oled_logic.c` so they can be host-tested. `vibrate` is a new setting saved as its own NVS key next to the unchanged settings snapshot.

**Tech Stack:** ESP-IDF via PlatformIO (pioarduino 55.03.312-1), LVGL through esp_lvgl_port, esp_lcd, esp_codec_dev (ES8311 + ES7210), LEDC; host tests are Python `unittest` that compile C with `cc`.

**Spec:** `docs/superpowers/specs/2026-12-30-waveshare-lr1121-oled-design.md`

## Global Constraints

- Env name `waveshare-lr1121`; Kconfig `ZELLO_BOARD_WAVESHARE_LR1121`; board JSON `boards/waveshare_lr1121.json`; defaults file `sdkconfig.pio.waveshare-lr1121.defaults`.
- 16 MB flash (`partitions.csv`), 8 MB octal PSRAM (already in `sdkconfig.defaults.esp32s3`).
- Pins: I2C SDA 13 / SCL 14 (OLED 0x3C @400 kHz, ES8311 0x18, ES7210 0x40, BQ27220 0x55); I2S MCLK 17, BCLK 18, WS 21, DOUT 16, DIN 15; PA_CTRL 8 (high = on); vibration 9 (high = on); BOOT 0, MENU 5, PTT 6 (active low, internal pull-ups); PWR 4 (external pull-up, polarity learned at runtime); LR1121 CS 42 held high; SD 1-bit CLK 12 / CMD 10 / D0 11.
- ES7210 records **MIC1 | MIC2 only, never MIC3** (MIC3 is the speaker loopback).
- Other boards behave exactly as before: every new behaviour is behind `#if CONFIG_ZELLO_BOARD_WAVESHARE_LR1121`, except the `vibrate` setting, which exists everywhere but only does something on this board.
- The settings snapshot blob stays byte-for-byte the same as today (no `SNAPSHOT_VERSION` bump). `vibrate` is its own NVS u8 key `"vibrate"`: 0 off, 1 light, 2 medium, 3 strong, defaulting to medium.
- Text-facing values for `vibrate` are exactly `off`, `light`, `medium`, `strong`.
- Vibration starting values: light 45 % / 100 ms, medium 70 % / 150 ms, strong 100 % / 250 ms, each starting with 20 ms at 100 %.
- Timings: button long press ≥ 1000 ms; screen off after 60 000 ms with no button press; channel activity keeps it lit until 60 000 ms after the talk burst ends; Wi-Fi fallback after 60 000 ms continuously without an IP (only after onboarding); MENU+BOOT held 3000 ms; a combo-started hotspot is stopped after 10 minutes; PWR is ignored until its level has been stable for 2000 ms; the Info screen closes after 10 000 ms.
- **Never flash or erase a device.** Verification means builds and host tests only.
- Commit on the current branch (`main`) by path, with the trailer `Co-authored-by: Copilot <223556219+Copilot@users.noreply.github.com>`. Do not push.
- Build from the repo on the external SSD (`/Volumes/T7Shield/Projects/scheff/scheff-zello`).

## Review Focus

1. **PWR held at power-on**: the user is holding PWR when the firmware starts. Expected: no volume-down, and PWR presses work normally once it has been released. Tested in Task 3 (`pwr-held-at-boot`).
2. **Millisecond counter wraparound**: `uint32_t` ms timestamps cross 0xFFFFFFFF during a hold or a timeout. Expected: timings stay correct. Tested in Task 3 (`wraparound`).
3. **MENU+BOOT combo**: neither MENU's nor BOOT's own short or long action may fire during the combo hold or on its release. Tested in Task 3 (`combo-swallows-buttons`).
4. **Corrupt or foreign `vibrate` NVS value** (e.g. 7): the board still boots and reads it as medium. Tested in Task 1 (`vibrate-garbage`).
5. **Backup import**: an older backup without `vibrate` leaves the current level unchanged. A backup with `vibrate: loud` is rejected as a whole, as any other bad value is. Tested in Task 2 (`yaml-vibrate`, `xml-vibrate`).

---

### Task 1: `vibrate` setting outside the snapshot

**Files:**
- Modify: `main/settings.h`, `main/settings.c`
- Test: `tests/storage/storage_tests.c`, `tests/test_storage.py`

**Interfaces:**
- Produces (in `settings.h`):
  - `typedef enum { SETTINGS_VIBRATE_OFF, SETTINGS_VIBRATE_LIGHT, SETTINGS_VIBRATE_MEDIUM, SETTINGS_VIBRATE_STRONG } settings_vibrate_t;`
  - `uint8_t vibrate;` added as the **last** member of `settings_t`.
  - `#define SETTINGS_SNAPSHOT_BYTES offsetof(settings_t, vibrate)` with `_Static_assert(SETTINGS_SNAPSHOT_BYTES == 1338, "settings snapshot layout changed")`.
  - `static inline const char *settings_vibrate_name(uint8_t level)` returns `"off"`, `"light"`, `"medium"` or `"strong"`, and `"medium"` when out of range.
  - `static inline bool settings_vibrate_parse(const char *s, uint8_t *out)` accepts exactly those four names (case-insensitive) or `"0"`–`"3"`.
- `settings_set_field(values, "vibrate", v)` uses `settings_vibrate_parse` and returns `ESP_ERR_INVALID_ARG` on any other value.

- [ ] **Step 1: Write the failing storage cases** in `storage_tests.c`, registered in `main()` and called from `test_storage.py` through `run_case`:
  - `vibrate-default`: fresh NVS → `settings_load()==ESP_OK`, `g_settings.vibrate == SETTINGS_VIBRATE_MEDIUM`.
  - `vibrate-roundtrip`: for each of `off light medium strong`: `settings_store("vibrate", name)==ESP_OK`. Reload and check the level matches. `nvs_get_u8("vibrate")` equals the enum value.
  - `vibrate-snapshot-layout`: after `settings_save()`, `nvs_get_blob("snapshot")` returns size 1348, with `version==1` and `size==1338`.
  - `vibrate-garbage`: valid snapshot plus `nvs_set_u8("vibrate", 7)` → `settings_load()==ESP_OK` and `vibrate == MEDIUM`.
  - `vibrate-invalid-input`: `settings_set("vibrate","loud")` and `settings_set("vibrate","4")` both return `ESP_ERR_INVALID_ARG`, and the value is unchanged.
- [ ] **Step 2: Run them to confirm they fail.** Run `python3 -m unittest tests.test_storage -v`. Expected: compile error (`vibrate` undeclared).
- [ ] **Step 3: Implement.**
  - `snapshot_t` becomes `{ uint32_t version; uint32_t size; unsigned char values[SETTINGS_SNAPSHOT_BYTES]; }`. Copy into and out of `settings_t` with `memcpy`, and put `SETTINGS_SNAPSHOT_BYTES` wherever `sizeof(settings_t)` is written or compared today.
  - `save_snapshot` writes the blob and then `nvs_set_u8("vibrate")` before the single `nvs_commit`.
  - Load reads `"vibrate"` after the blob: if it's missing or > 3, use medium; any other read error is returned.
  - Add `"vibrate"` to `FIELDS` as `F_U8`, max 3, so `settings_print` and `valid_settings` cover it. Add the named parse branch in `settings_set_field` (next to `network`), and set the default to medium in `set_defaults`.
- [ ] **Step 4: Run the tests to confirm they pass.** Run `python3 -m unittest tests.test_storage -v`. Expected: all OK, including every existing case.
- [ ] **Step 5: Commit** `main/settings.h main/settings.c tests/storage/storage_tests.c tests/test_storage.py` with the message "settings: add vibrate level stored beside the snapshot".

### Task 2: `vibrate` in the web config, backups and page

**Files:**
- Modify: `main/web_config.c`, `main/web/index.html`
- Test: `tests/web/handlers.c`, `tests/test_web.py`, `tests/web/browser.test.cjs`

**Interfaces:**
- Consumes: `settings_vibrate_name`, `settings_vibrate_parse` and `settings_t.vibrate` from Task 1.
- Produces:
  - Status JSON: `audio.vibrate` holds the level as a name, and `device.vibrate` is a bool (true only when `CONFIG_ZELLO_BOARD_WAVESHARE_LR1121`).
  - Audio POST accepts `"vibrate": "<name>"`.
  - YAML backup line `  vibrate: <name>` under `settings:`.
  - XML settings attribute `vibrate="<name>"`.

- [ ] **Step 1: Write the failing handler cases** in `handlers.c`, added to the `cases` list in `test_web.py`:
  - `json-vibrate`: the status JSON has `audio.vibrate == "medium"` by default. POSTing audio `{"vibrate":"strong"}` sets it to `SETTINGS_VIBRATE_STRONG`. `{"vibrate":"loud"}` and `{"vibrate":3}` leave it unchanged and return 400 (the update callback returns `ESP_ERR_INVALID_ARG`).
  - `yaml-vibrate`:
    - The export contains `vibrate: light` when the level is light.
    - Importing a backup with no `vibrate` key leaves the level unchanged.
    - Importing one with `vibrate: loud` fails and changes nothing.
  - `xml-vibrate`: the same three checks for the XML attribute.
- [ ] **Step 2: Run them to confirm they fail.** Run `python3 -m unittest tests.test_web.HandlerTests -v`. Expected: FAIL in the new cases.
- [ ] **Step 3: Implement** in `web_config.c`, beside each `ptt_latch` site (YAML write ~409, YAML read ~462, XML ~550, JSON ~672, `update_audio` ~810). Add `device.vibrate` in the device object (~681).
- [ ] **Step 4: Page.**
  - In `index.html`, add `<label for="vib">Vibrate</label><select id="vib">` with options off/light/medium/strong, in the audio section after the latch checkbox, wrapped in an element hidden unless `s.device.vibrate`.
  - Fill it from `s.audio.vibrate` where `latch` is filled (~308). Send `vibrate:$('vib').value` in the audio payload (~395) only when the device reports a motor.
- [ ] **Step 5: Browser test.** In `browser.test.cjs`, add `vibrate: 'medium'` to the fixture's audio and `device.vibrate`. Add the test `vibration choice shows only on devices with a motor and is saved`:
  - With `device.vibrate:false`, the select is hidden and the audio POST has no `vibrate`.
  - With `true`, choosing `strong` posts `vibrate:'strong'`.
- [ ] **Step 6: Run the web tests.** Run `python3 -m unittest tests.test_web -v`. Expected: all OK.
- [ ] **Step 7: Commit** the files listed above with the message "web: vibrate level in settings, backups and page".

### Task 3: Pure OLED UI logic

**Files:**
- Create: `main/oled_logic.h`, `main/oled_logic.c` (no ESP-IDF includes; `<stdbool.h>` and `<stdint.h>` only)
- Test: `tests/test_runtime.py` (new `OledLogicTests` class, using `RuntimeTests.run_c` style with `extra_sources=(ROOT/"main/oled_logic.c",)`)

**Interfaces (Produces).** All times are `uint32_t now_ms`, and differences use unsigned subtraction so they survive wraparound.
- `typedef enum { BTN_NONE, BTN_SHORT, BTN_LONG } btn_event_t;`
  - `typedef struct { bool down; bool long_sent; bool swallowed; uint32_t since; } btn_t;`
  - `btn_event_t btn_poll(btn_t *b, bool down, uint32_t now_ms);` returns `BTN_LONG` once when a hold reaches 1000 ms, or `BTN_SHORT` on a release before 1000 ms. It returns nothing for a swallowed press.
  - `void btn_swallow(btn_t *b);` makes the current press, if any, produce no event.
- `typedef struct { bool known; int last_level; int idle_level; uint32_t since; } pwr_key_t;`
  - `void pwr_key_init(pwr_key_t *k, int level, uint32_t now_ms);`
  - `bool pwr_key_down(pwr_key_t *k, int level, uint32_t now_ms);` returns false until the level has been stable for 2000 ms. That level then becomes idle, and the function returns `level != idle_level`.
- `typedef struct { bool lit; bool forced_off; uint32_t button_at; bool rx; uint32_t rx_end; } oled_saver_t;`
  - `void oled_saver_init(oled_saver_t *s, uint32_t now_ms);` starts lit.
  - `void oled_saver_button(oled_saver_t *s, uint32_t now_ms);` lights the screen and clears `forced_off`.
  - `void oled_saver_receiving(oled_saver_t *s, bool receiving, uint32_t now_ms);` lights the screen on a false→true change (clearing `forced_off`) and records the end on true→false.
  - `void oled_saver_force_off(oled_saver_t *s);`
  - `bool oled_saver_lit(oled_saver_t *s, uint32_t now_ms);` is true when not forced off AND (within 60 000 ms of the last button press, OR receiving, OR within 60 000 ms of `rx_end`).
- `typedef struct { bool down; uint32_t since; bool fired; } wifi_fallback_t;`
  - `bool wifi_fallback_poll(wifi_fallback_t *w, bool onboarded, bool has_ip, uint32_t now_ms);` returns true exactly once per outage, after 60 000 ms continuously without an IP while onboarded. It re-arms when an IP returns.
- `typedef struct { bool held; uint32_t since; bool fired; } combo_t;`
  - `bool combo_poll(combo_t *c, bool menu_down, bool boot_down, uint32_t now_ms);` returns true once per hold when both buttons have been down for 3000 ms.
  - `bool combo_engaged(const combo_t *c);` is true while both are down.

- [ ] **Step 1: Write the failing tests.** Each is one `run_c` program with `assert`s:
  - `test_short_and_long_press`: down at t=0 and up at 999 gives SHORT. A down held to 1000 gives LONG once, and the release then gives NONE.
  - `test_pwr_held_at_boot`: init with level 0 at t=0, still 0 at t=5000 (the user was holding it), release to level 1 at 5000. `pwr_key_down` is false throughout. At t=7000 (level 1 stable for 2 s) it is false; at t=7100 level 0 makes it true.
  - `test_pwr_idle_at_boot`: init with level 1, stable until 2000. Level 0 at 2100 gives true.
  - `test_saver_timeout`: lit until 59 999 and dark at 60 000. A button press relights it.
  - `test_busy_channel_cannot_hold_screen`: start receiving at 30 000 and stop at 200 000. It is lit at 200 000 + 59 999 and dark at 200 000 + 60 000. A force-off while receiving stays off until the next button press or a new receive start.
  - `test_wifi_fallback`: onboarded with no IP from t=0: false at 59 999, true at 60 000, then false again. An IP at 70 000 followed by a loss at 80 000 gives true at 140 000. Never true when `onboarded=false`.
  - `test_combo_swallows_buttons`: MENU and BOOT both down from t=0. `combo_poll` is true once at 3000. The caller pattern (swallow both while `combo_engaged`) means neither `btn_poll` returns SHORT or LONG through the release at 4000.
  - `test_wraparound`: repeat the long-press and saver checks starting at `now = 0xFFFFFFFFu - 500`.
- [ ] **Step 2: Run them to confirm they fail.** Run `python3 -m unittest tests.test_runtime.OledLogicTests -v`. Expected: compile error (missing `oled_logic.h`).
- [ ] **Step 3: Implement** `oled_logic.c` to the interfaces above.
- [ ] **Step 4: Run the tests to confirm they pass.** Run `python3 -m unittest tests.test_runtime -v`. Expected: all OK.
- [ ] **Step 5: Commit** `main/oled_logic.[ch] tests/test_runtime.py` with the message "oled: host-tested button, screen and Wi-Fi fallback timing".

### Task 4: Board target, board layer, audio and display (boots to a placeholder screen)

**Files:**
- Modify: `main/Kconfig.projbuild` (new choice entry "Waveshare ESP32-S3-LR1121-OLED-1.54"), `platformio.ini` (an `[env:waveshare-lr1121]` copied from `wio-tracker-l2` with board `waveshare_lr1121` and the defaults file below, keeping the watchdog-reset and DTR/RTS lines), `main/CMakeLists.txt`, `main/board.h`, `main/board.c`, `main/audio.c`, `main/display.h`, `main/display.c`, `main/sdcard.c` (only if SDMMC 1-bit pins are per-board defines)
- Create: `boards/waveshare_lr1121.json` (copy `wio_tracker_l2.json`, renamed), `sdkconfig.pio.waveshare-lr1121.defaults`, `main/ui_oled.c` (a placeholder in this task)

**Interfaces:**
- Produces (in `board.h`, board block):
  - `BOARD_PTT_BUTTON 6`, `BOARD_MENU_BUTTON 5`, `BOARD_BOOT_BUTTON 0`, `BOARD_PWR_BUTTON 4`
  - `esp_err_t board_vibrate(uint8_t level);` takes a `settings_vibrate_t` and is a non-blocking no-op for `OFF`.
  - `bool board_charging(void);` returns true when the BQ27220 average current is > 0.
  - The existing `board_init`, `board_audio_power`, `board_battery_percent`, `board_main_i2c_bus` and `board_codec_i2c_bus` cover this board.
- Produces (in `display.h`): `DISPLAY_H_RES 128`, `DISPLAY_V_RES 64`. The existing display API is implemented, and both test-pattern calls return `ESP_ERR_NOT_SUPPORTED`.
- Produces: `ui_start`, `ui_saver_active` (returns false in this task) and `ui_saver_key` (returns false) in `ui_oled.c`.

- [ ] **Step 1: Target plumbing.**
  - Add the Kconfig choice.
  - `sdkconfig.pio.waveshare-lr1121.defaults` sets `CONFIG_ZELLO_BOARD_WAVESHARE_LR1121=y`, `CONFIG_LV_FONT_UNSCII_8=y`, `CONFIG_LV_FONT_UNSCII_16=y`, `CONFIG_LV_FONT_DEFAULT_UNSCII_8=y`, and `CONFIG_LV_COLOR_DEPTH_1=y` if esp_lvgl_port's monochrome path needs it (check `esp_lvgl_port` docs for `monochrome = true`).
  - In `CMakeLists.txt`, if `CONFIG_ZELLO_BOARD_WAVESHARE_LR1121`, remove `ui.c ui_wifi.c ui_account.c ui_channels.c ui_home.c ui_saver.c saver_logo.c ui_notes.c` from `srcs` and append `ui_oled.c oled_logic.c`.
  - Add Waveshare's SSD1309 component to `main/idf_component.yml` only if Step 4 needs it.
- [ ] **Step 2: Board layer** (`board.c` block):
  - One I2C master bus on 13/14, returned by both bus getters.
  - Make GPIO 8 and 9 outputs, driven low.
  - Make GPIO 42 an output, driven high.
  - Configure MENU, BOOT and PTT as inputs with pull-ups, and PWR as an input with no pull.
  - Battery percent and charging: reuse the T-Display-P4 BQ27220 code. Factor it into a static helper shared by both blocks rather than copying it.
  - `board_vibrate`:
    - LEDC low-speed timer at 20 kHz with 10-bit resolution on GPIO 9.
    - A static table `{duty_pct, ms}` = `{0,0},{45,100},{70,150},{100,250}`.
    - Run 100 % for 20 ms, then `duty_pct` for the rest of `ms`, then 0. The changes are driven by one `esp_timer` one-shot that re-arms itself.
- [ ] **Step 3: Audio block** in `audio.c`:
  - Standard (not TDM) stereo I2S0 at `AUDIO_RATE`, with MCLK at 256 × the sample rate.
  - ES8311 in `ESP_CODEC_DEV_WORK_MODE_DAC` with `pa_pin = -1`; the amp is switched with `board_audio_power`.
  - ES7210 with `ES7210_SEL_MIC1 | ES7210_SEL_MIC2`.
  - `AUDIO_STEREO_IO 1`, `MIC_SLOT (-1)`.
  - Use the Tab5 block for the ES7210 calls and the Wio block for the ES8311-as-DAC calls.
- [ ] **Step 4: Display block** in `display.c`:
  - esp_lcd I2C panel IO at 0x3C, 400 kHz, `control_phase_bytes 1`, `dc_bit_offset 6`, `lcd_cmd_bits 8`, `lcd_param_bits 8`.
  - Panel: try IDF's `esp_lcd_new_panel_ssd1306` with `ssd1306 height 64` first. If its init sequence does not compile or is unsuitable for the SSD1309 (`0xAD` charge pump vs external VCC), use Waveshare's `esp_lcd_new_panel_ssd1309` component.
  - LVGL through `lvgl_port_add_disp` with `monochrome = true`, `hres 128`, `vres 64`, and a full-screen buffer.
  - `display_set_brightness` sends contrast `0x81, level`. `display_backlight(on)` calls `esp_lcd_panel_disp_on_off`.
  - `display_reveal` turns the panel on.
- [ ] **Step 5: Placeholder `ui_oled.c`**: `ui_start` takes the display lock, draws "Scheff" centred in unscii_16, then calls `display_reveal()`.
- [ ] **Step 6: Build the new env.** Run `./scripts/build-upload-monitor.sh --waveshare-lr1121 --just-build` (the flag itself is added in this step: a case in `build-upload-monitor.sh` next to `--cardputer-adv`, plus the usage line). Expected: `SUCCESS` and `.pio/build/waveshare-lr1121/firmware.bin` exists. **Do not flash.**
- [ ] **Step 7: Build one existing env to prove nothing else changed.** Run `./scripts/build-upload-monitor.sh --wio-tracker-l2 --just-build`. Expected: SUCCESS.
- [ ] **Step 8: Commit** all the files above with the message "waveshare-lr1121: board target, audio, OLED display".

### Task 5: OLED UI, buttons, vibration and Wi-Fi recovery

**Files:**
- Modify: `main/ui_oled.c`, `main/ptt.c`, `main/web_config.h`, `main/web_config.c`
- Test: host tests for the logic come from Task 3. This task is verified by building, and the hardware checklist in the spec is run when the board arrives.

**Interfaces:**
- Consumes:
  - From Task 3: `btn_*`, `pwr_key_*`, `oled_saver_*`, `wifi_fallback_poll`, `combo_*`.
  - From Task 4: `board_vibrate`, `board_charging` and the button defines.
  - `zello_get_status`, `zello_set_changed_cb`, `zello_set_channel`, `channel_list_get(NULL, true|false, …)`, `onboard_complete`, `onboard_*_done`, `onboard_set_ui_cb`, `net_wifi_has_ip`, `net_wifi_sta_ip`, `net_wifi_ap_*`, `web_config_access_code`, `settings_store`, `audio_set_volume`, `display_backlight`, `esp_app_get_description()->version`.
- Produces: `esp_err_t web_config_hotspot_start(void);` in `web_config.h`. It starts the setup hotspot (`net_wifi_ap_start`) on demand. The existing stop logic stops it once an onboarding step is saved and the station has an IP.

- [ ] **Step 1: Input task** (10 ms period, priority 5):
  - Feed MENU and BOOT to `btn_poll`, PWR to `pwr_key_down` then `btn_poll`, and all of them to `combo_poll`. While `combo_engaged`, call `btn_swallow` on MENU and BOOT.
  - Actions:
    - MENU short: next channel.
    - MENU long: Info screen.
    - BOOT short: volume +10, capped at 100.
    - BOOT long: `oled_saver_force_off`.
    - PWR short: volume −10, floored at 0.
    - PWR long: nothing.
    - Combo: `web_config_hotspot_start()`, and remember `combo_ap_at = now`.
  - A press that finds the screen dark only wakes it (no action), except PTT.
  - Each poll, call `oled_saver_receiving` with `status.receiving`. Each frame, call `display_backlight(oled_saver_lit(...))`.
  - **Vibration:** on a receiving false→true change, call `board_vibrate(g_settings.vibrate)`.
  - **Wi-Fi fallback:** if `wifi_fallback_poll(...)` returns true, call `web_config_hotspot_start()` and set `fallback_ap = true`. When `net_wifi_has_ip()` returns and `fallback_ap` is set, call `net_wifi_ap_stop()`.
  - Stop a combo-started hotspot after 600 000 ms.
- [ ] **Step 2: Next channel.** Take the favourites (`channel_list_get(NULL, true, …)`), or all channels in most-used order if there are none. Pick the entry after `status.channel` (wrapping round) and call `zello_set_channel`. Show the name in a 1.5 s overlay.
- [ ] **Step 3: Volume.** Call `settings_store("volume", "<n>")` and `audio_set_volume(n)`, and show "vol N" in a 1.5 s overlay.
- [ ] **Step 4: Screens.** Draw them in LVGL with unscii_8 and unscii_16 at the layouts in the spec:
  - **Home:**
    - Inverted title bar: channel, Wi-Fi bars from RSSI, battery % and a `+` when `board_charging()`.
    - Big line: talker, `TX`/`TX…` with the whole screen inverted, or "N online".
    - Status line: state or error, and "vol N".
  - **Setup:** shown when not onboarded, or while the fallback or combo hotspot is up. Lines: `net_wifi_ap_ssid()`, `192.168.4.1`, `code <access code>`, and the next step (Wi-Fi/account/channel).
  - **Info:** SSID, IP, `code <access code>`, and version. MENU closes it, or it closes itself after 10 000 ms.
  - The title bar and status line shift by 1 px every 5 minutes.
  - Redraw on the zello, onboard and channel callbacks and on a 1 s tick. Always hold `display_lock()`.
- [ ] **Step 5: `ui_saver_active()`** returns `!oled_saver_lit(...)`. `ui_saver_key()` returns false.
- [ ] **Step 6: `ptt.c`:** put the `ui_saver_active()` blocking lines inside `#if !CONFIG_ZELLO_BOARD_WAVESHARE_LR1121`. On this board, a PTT press calls `ui_oled_wake()`, declared in `ui.h` under the board guard as `void ui_oled_wake(void);`, which calls `oled_saver_button`.
- [ ] **Step 7: `web_config_hotspot_start`** in `web_config.c` calls `net_wifi_ap_start()` and logs "setup hotspot up (on request)". Update the hotspot comment in `web_config.h` to describe the on-demand start.
- [ ] **Step 8: Build.** Run `./scripts/build-upload-monitor.sh --waveshare-lr1121 --just-build`. Expected: SUCCESS, no new warnings in `ui_oled.c`. **Do not flash.**
- [ ] **Step 9: Run the host tests.** Run `python3 -m unittest discover -s tests -v`. Expected: all OK.
- [ ] **Step 10: Commit** the files above with the message "waveshare-lr1121: OLED UI, buttons, vibration, Wi-Fi recovery".

### Task 6: CI, site, docs, and every env built

**Files:**
- Modify: `.github/workflows/build.yml` (matrix line 68: add `waveshare-lr1121`), `site/devices.json`, `README.md`
- Test: `tests/test_site.py` / `tests/test_build_script.py`, if they enumerate envs

**Interfaces:** none new.

- [ ] **Step 1: `site/devices.json`.** Add `{"env": "waveshare-lr1121", "name": "Waveshare ESP32-S3-LR1121-OLED-1.54", "chip": "ESP32-S3", "note": "Buttons only: PTT talks, MENU changes channel (hold for info), BOOT/PWR change volume. Hold MENU+BOOT 3 s for the setup hotspot."}`.
- [ ] **Step 2: README.** Add the board to the supported-board list, the build command list (`--waveshare-lr1121`) and the per-board defaults note. Add a short section on the button map, the Wi-Fi recovery paths and the vibration setting. Note that the LR1121 radio is unused, and say whether the microSD slot is supported, based on what Task 4 did.
- [ ] **Step 3: Run the site and build-script tests.** Run `python3 -m unittest tests.test_site tests.test_build_script -v`. Expected: OK. If either test lists envs, extend it to include `waveshare-lr1121`.
- [ ] **Step 4: Build every firmware env.** Run `--tdisplay-p4`, `--tdeck`, `--wio-tracker-l2`, `--tanmatsu`, `--tab5`, `--cardputer-adv` and `--waveshare-lr1121`, each with `--just-build`. Expected: SUCCESS for every env. **Do not flash.**
- [ ] **Step 5: Full host test suite.** Run `python3 -m unittest discover -s tests -v`. Expected: all OK.
- [ ] **Step 6: Commit** the files above with the message "waveshare-lr1121: CI, flasher site and README". Do not push.
- [ ] **Step 7: Clean up** `/tmp/ws1121`, `/tmp/pdfv` and `/tmp/sch_*.png`.
