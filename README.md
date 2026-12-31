# Scheff for Zello

**Scheff for Zello** (`scheff-zello`) is a [Zello](https://zello.com) push-to-talk client for the **LilyGO T-Display-P4**
(ESP32-P4 + ESP32-C6), the **LilyGO T-Deck / T-Deck Plus** (ESP32-S3), the
**Seeed Wio Tracker L2** (ESP32-S3), the **Nicolai Electronics Tanmatsu**
(ESP32-P4 + ESP32-C6), the **M5Stack Tab5** (ESP32-P4 + ESP32-C6), the
**M5Stack Cardputer-Adv** (ESP32-S3) and the **Waveshare
ESP32-S3-LR1121-OLED-1.54** (ESP32-S3), built on ESP-IDF with an LVGL UI.

It signs in to the [Zello Channels API](https://github.com/zelloptt/zello-channel-api)
over a WebSocket, joins one channel, and carries voice both ways as Opus through
the board's own microphone and speaker — no extra hardware — along with the
channel's text messages, which every board can read and send. Everything is configurable from the touch screen or from a browser.

Board bring-up (display, touch, audio, power rails, Wi-Fi coprocessor) follows
`camillia-mt` and `echolink-p4`, and the setup flow is deliberately the same
shape as `echolink-p4`'s: a setup hotspot on first boot, step-by-step
onboarding mirrored on screen and in the browser, and one YAML file that backs up
every setting.

```
           ESP32-P4 ──── ES8311 codec ── mic / NS4150B speaker
              │  │
              │  └────── RM69A10 AMOLED 568x1232 + GT9895 touch (MIPI-DSI)
              │
        SDIO  └───────── ESP32-C6 (ESP-Hosted) ── Wi-Fi ── wss://zello.io/ws
```

## Status

Builds clean and flashes. The protocol, audio path, UI and web config are all
implemented; it has not yet been through a long soak test on hardware.

## Hardware

### LilyGO T-Display-P4

- **LilyGO T-Display-P4 V1.0** (ECO2 silicon, 16 MB flash, HEX PSRAM).
  `boards/tdisplay_p4.json` and `sdkconfig.pio.p4.defaults` select the pre-rev-3.0
  chip revision; on rev 3.0+ silicon drop `CONFIG_ESP32P4_SELECTS_REV_LESS_V3`.
- The **ESP32-C6** coprocessor must be running ESP-Hosted slave firmware
  matching `third_party/esp_hosted` (v2.12.x) — the LilygoBox factory image
  does. `scripts/flash-c6.sh` reflashes it if another project overwrote it.
- Push-to-talk is the big button on screen. The **BOOT button** is the screen
  button (see *Screensaver* below).

### LilyGO T-Deck / T-Deck Plus

- ESP32-S3 with 16 MB flash and 8 MB PSRAM; the Wi-Fi is the S3's own, so there
  is no coprocessor firmware to flash. The T-Deck Pro and T-Deck Max are
  different boards and are not supported.
- 320x240 LCD with touch, the QWERTY keyboard and the trackball all work. The
  UI is the same as the P4's at a compact size; the keyboard types into text
  fields, and the trackball moves between controls.
- Push-to-talk, on the home screen:
  - **Hold the trackball click** to talk.
  - **Space** starts talking and a second press stops (the keyboard can only
    report presses, not a key being held).
  - The **Talk button** along the bottom of the screen, by touch.
- Elsewhere the trackball click selects; on the home screen, where the click
  means talk, **Enter** presses the control the trackball has highlighted.
- **Hold the trackball click** for 2 s anywhere but the home screen to bring up
  the screensaver; hold it again, or type any key, to wake.
- Audio is the ES7210 microphone ADC and the MAX98357A speaker amplifier. The
  LoRa radio and GPS are left off.

### Seeed Wio Tracker L2

- ESP32-S3 with 16 MB flash and 8 MB PSRAM, using the S3's own Wi-Fi.
- 320x240 NV3031B LCD (QSPI) with GT911 touch. It has no keyboard, so text is
  typed on the on-screen keyboard; the UI is the T-Deck's compact layout.
- Push-to-talk: **hold the button on GPIO0**, or the **Talk button** on screen.
  The **Wake** button on top is the screen button.
- Home puts the volume up the right-hand side of the activity panel, so the
  panel gets that row's height.
- Audio is the ES8311 DAC into the speaker amplifier and the ES7243E microphone
  ADC, sharing one I2S port. Which ES7243E channel carries the microphone is not
  confirmed yet: `MIC_SLOT` in `main/audio.c` averages both for now, and the
  boot log reports each channel's peak level.
- The battery is read through the ADS1115 ADC; the LoRa radio and GNSS stay off.

### M5Stack Tab5

- ESP32-P4 (pre-rev-3.0, like the T-Display-P4) with 16 MB flash and 32 MB
  PSRAM; Wi-Fi is its ESP32-C6 over ESP-Hosted. The Tab5 build uses upstream
  ESP-Hosted 2.12.13 (as arduino-esp32 does), which works with the C6's stock
  slave firmware, rather than the T-Display-P4's LilyGO fork. The C6 is
  power-cycled through the IO expander and reset at every boot.
- The 5" 720x1280 MIPI-DSI screen in portrait. Both panel variants are
  detected at boot from the touch controller: ST7123 (current) or ILI9881C
  with GT911 touch (early units). There is no keyboard; text is typed on the
  on-screen keyboard, with the T-Display-P4's layout.
- Push-to-talk is the **Talk button** on screen. The Tab5 has no button the
  firmware can read, so **touching the screensaver** stands in for the screen
  button: a tap relights a dark screen, a double tap or a 2 s hold wakes it.
- Audio is the ES8388 DAC into the speaker amplifier and the ES7210 microphone
  ADC, sharing one I2S port. Which ES7210 channel carries the microphone is
  not confirmed yet: `MIC_SLOT` in `main/audio.c` averages both.
- A USB audio adapter or headset (UAC 1.0, as on the Tanmatsu) in the USB-A
  port takes over the microphone and playback while plugged in, hot-plugged.
- The battery is read through the INA226 monitor (2S pack).

### Nicolai Electronics Tanmatsu

- ESP32-P4 with 16 MB flash and 32 MB PSRAM, Wi-Fi on its ESP32-C6 over
  ESP-Hosted. The board support is [badge-bsp](https://github.com/badgeteam/esp32-component-badge-bsp),
  as in wadamesh; the C6 keeps the ESP-Hosted firmware the badge.team launcher
  installed, and is power-cycled through the coprocessor at boot.
- The 800x480 LCD (turned to landscape) and the full keyboard. Typing anywhere
  on the home screen starts a channel message; **Enter** sends it. Arrows and
  Tab move between controls, Esc goes back, and the volume keys set the volume.
  The **Power** button is the screen button, and any key also wakes it.
- **Microphone via USB**: the Tanmatsu has no microphone of its own. Plug a
  USB audio adapter (any UAC 1.0 sound card with 16-bit PCM at 16 or 48 kHz,
  e.g. a C-Media one) into the USB-A port and it provides the mic, hot-plugged;
  its output then carries playback too. Without one the Talk button reads
  *no microphone* and you listen and send text.
- **F1** (the X key) is push-to-talk from any screen: hold to talk, or tap to
  toggle with the latching talk setting.
- Without an adapter, audio is the ES8156 DAC into the speaker and the **headphone jack**. Plugging
  in headphones mutes the speaker (the coprocessor switches the amplifier);
  the volume control drives both.
- Flashing this firmware **replaces the badge.team launcher** and its apps on
  the internal flash. [recovery.tanmatsu.cloud](https://recovery.tanmatsu.cloud)
  puts the launcher back.

### M5Stack Cardputer-Adv

- ESP32-S3 with **8 MB flash and no PSRAM**, using the S3's own Wi-Fi. Without
  PSRAM everything shares the S3's internal RAM, so the build trims to fit:
  the receive buffer is shorter (0.5 s rather than 2 s), at most **48 saved
  channels** (a longer import or backup is refused), half the channel-activity
  history, one task for both Opus encoding and decoding, which also share one
  block of memory (Zello is half duplex, so audio that overlaps your own
  transmission is not played), a single smaller display buffer, a leaner
  Wi-Fi driver that starts before the audio, and TLS frees its
  buffers between records. The daily update check waits until there is
  internal RAM to spare, the web config serves three connections at a time,
  and `status` on the serial console shows the free internal RAM. The
  partition table is `partitions_8mb.csv`: the same partitions, smaller.
- The 240x135 LCD in landscape above the Cardputer keyboard, with the
  CardputerZero's keys: **hold Space** to talk on the home screen (or tap to
  toggle with the latching talk setting), or hold the **G0** button on the
  top edge. The arrows are fn+; . , / (and plain ; . , / when no text field
  has focus), **`** is Esc (fn+` types it, shift+` gives ~), fn+Backspace is
  delete, and - / = (or +) set the volume when no text field has focus
  (fn+- / fn+= anywhere). Any key wakes the screensaver.
- Channel activity and the message field have a **Chat** screen of their own,
  opened from the button on the home screen, as on the CardputerZero's LCD.
- Audio is the ES8311 codec: the MEMS microphone, and the speaker through its
  NS4150B amplifier. The battery is read through the ADC on GPIO10; the IMU and
  the expansion port stay off.

### Waveshare ESP32-S3-LR1121-OLED-1.54

- ESP32-S3 with 16 MB flash and 8 MB PSRAM, using the S3's own Wi-Fi. The
  LR1121 LoRa radio is unused (held off).
- A 1.54" 128x64 monochrome OLED (SSD1309) and four buttons, so it has its own
  small UI instead of the touch screens: a title bar (channel, scrolling if
  it is long, Wi-Fi bars, battery with `+` while charging), who is talking (scrolling if the name is long; or `TX`, the whole screen
  inverted, while you talk; or how many are online) and the Zello state with
  the volume. Setup is done in a browser (the web config).
- Buttons:

  | Button | Press | Hold 1 s |
  |---|---|---|
  | **PTT** | hold to talk (or tap to toggle with the latching talk setting) | — |
  | **MENU** | next favourite channel (the most used ones if there are no favourites) | Info: Wi-Fi network, IP address, access code, version |
  | **BOOT** | volume down 10 | screen off |
  | **PWR** | volume up 10 | nothing (held 3 s it switches the board off) |

- The screen goes dark after 60 s without a button press; someone talking
  lights it for up to 60 s after they stop. A press that finds it dark only
  wakes it, except **PTT**, which wakes it and talks.
- **Wi-Fi recovery**, as the board has no keyboard: if Wi-Fi has had no
  address for 60 s, the setup hotspot (`Scheff-XXXX`, page at
  http://192.168.4.1) comes up alongside the retries and goes again once Wi-Fi
  is back. **Holding MENU and BOOT together for 3 s** starts it at any time,
  for 10 minutes. The screen shows the hotspot's name, address and the access
  code while it is up.
- **Vibration**: the motor buzzes when someone starts talking. The
  *Vibration* setting in the web config's audio section (`vibrate` in backups
  and on the console) is `off`, `light`, `medium` (the default) or `strong`;
  other boards have no motor and ignore it.
- Audio is the ES8311 DAC into the NS4150B speaker amplifier and the ES7210
  microphone ADC (two microphones, averaged), sharing one I2S port. The
  battery is read through the BQ27220 fuel gauge. There is no microSD slot:
  backups are downloaded and imported through the browser only, and after a
  crash the core dump stays in flash (no crash reports).

### M5Stack CardputerZero

- A Linux (arm64) handheld, so this is an app, not firmware: a `.deb` that
  shows up in the APPLaunch menu. The same code runs on top of a small
  ESP-IDF/FreeRTOS shim in `linux/compat` and a HAL in `linux/hal`.
- The UI is drawn on the 320x170 LCD, or in a window when started from a
  desktop session (`SCHEFF_DISPLAY=window|lcd` overrides the choice).
- Keys: **hold Space** to talk on the home screen (or tap to toggle with the
  latching talk setting). The fn
  layer gives arrows (fn+F/X/Z/C), volume (fn+S/D) and brightness (fn+U/I).
  Tap **Esc** to go back; **hold Esc** for 3 s to quit (a ring counts it down on screen).
- In a window it is a desktop app: the window resizes (the layout reflows,
  with channel activity and the message field on the home screen) and
  remembers its size and position (`window.conf`). The mouse clicks,
  scrolls with the wheel and highlights what it is over. A regular keyboard
  types as usual: hold Space to talk, Esc goes back, Tab/arrows move,
  Ctrl/Cmd+Up/Down change the volume, Ctrl/Cmd+V pastes, F11 toggles
  fullscreen and Ctrl/Cmd+Q (or closing the window) quits. The built-in
  keyboard keeps its fn layer. The header leaves Wi-Fi and battery to the
  desktop, and there is no idle screensaver in a window.
- Wi-Fi belongs to the OS: connect in the system settings, and the app signs
  in once the network is up. The web config is served on port **8960** of the
  device's address.
- Channel activity and the message field have a **Chat** screen of their own
  on the LCD, opened from the button on the home screen.
- Audio goes through SDL; the volume is the system's (ALSA mixer). A USB
  headset's microphone is preferred over the built-in one and can be plugged
  in while the app runs.
- Settings and channels live in `~/.config/scheff-zello`.

## Installing

Flash a release from the browser at
**[oumike.github.io/scheff-zello](https://oumike.github.io/scheff-zello/)**
(desktop Chrome or Edge), or write a `scheff-zello-<board>.bin` from
[Releases](https://github.com/oumike/scheff-zello/releases) at offset 0:
`esptool.py write_flash 0x0 scheff-zello-<board>.bin`. The browser flasher
keeps the saved settings unless you choose to erase; the release `.bin` is the
complete image and resets them.

On the CardputerZero, install `scheff-zello-cardputer-zero-v<version>_arm64.deb`
from Releases with `sudo apt install ./scheff-zello-cardputer-zero-*.deb`.

### bmorcelli's Launcher

[Launcher](https://github.com/bmorcelli/Launcher) lists Scheff for Zello under
**OTA** from LauncherHub, which indexes the full `scheff-zello-<board>.bin`
of each release:

| Board | Launcher category |
| --- | --- |
| `tdeck` | `t-deck` |
| `tab5` | `tab5` |
| `tdisplay-p4` | `t-display-p4` |
| `wio-tracker-l2` | `seeedstudio_wio_tracker_l2` |
| `cardputer-adv` | `cardputer-adv` |

The Tanmatsu and the Waveshare LR1121 board have no Launcher port. Under
Launcher the device runs Launcher's partition table: Launcher reads ours from
the full image and adds a `storage` FAT partition for the channel list (448 KB
rather than 4 MB, which is plenty), settings stay in NVS, and over-the-air
updates are off (Launcher keeps itself in one of the app slots); update from
Launcher instead. Its 64 KB `coredump` partition may be too small for a core
dump, so a crash report may come without one.

## Building

PlatformIO fetches and manages ESP-IDF itself; no separate install is needed.

```sh
./scripts/build-upload-monitor.sh            # T-Display-P4: build, flash, then monitor
./scripts/build-upload-monitor.sh --tdeck    # T-Deck: build, flash, then monitor
./scripts/build-upload-monitor.sh --wio-tracker-l2   # Wio Tracker L2
./scripts/build-upload-monitor.sh --tanmatsu # Tanmatsu (replaces the launcher)
./scripts/build-upload-monitor.sh --tab5     # M5Stack Tab5
./scripts/build-upload-monitor.sh --cardputer-adv   # M5Stack Cardputer-Adv
./scripts/build-upload-monitor.sh --waveshare-lr1121   # Waveshare ESP32-S3-LR1121-OLED-1.54
./scripts/build-upload-monitor.sh -Z        # CardputerZero: build the .deb, install on mike@basil
./scripts/build-upload-monitor.sh -Z --cz-host=user@host   # ... on another CardputerZero
./scripts/build-upload-monitor.sh -B         # compile only, no device needed
./scripts/build-upload-monitor.sh --port /dev/cu.usbmodem1101
./scripts/build-upload-monitor.sh -E         # erase flash first (wipes settings)
./scripts/build-upload-monitor.sh --help     # every option
```

ESP-IDF's framework and build directories must resolve to paths without spaces.
The helper falls back to `~/.cache/scheff-zello/platformio` if its default core
resolves through a symlink to a path containing spaces. Explicit paths can be
set with `ZELLO_PIO_CORE_DIR` and `ZELLO_BUILD_DIR`.

Host-side correctness regressions run with `python3 -m unittest discover -s tests -v`
(Python 3, a C compiler, Node.js, and the ESP-IDF framework fetched by PlatformIO;
no device is accessed).

The T-Display-P4 is the default board; `--tdeck` selects the T-Deck,
`--wio-tracker-l2` the Wio Tracker L2, `--tanmatsu` the Tanmatsu, `--tab5`
the Tab5, `--cardputer-adv` the Cardputer-Adv and `--waveshare-lr1121` the
Waveshare ESP32-S3-LR1121-OLED-1.54. Each board
builds into its own directory. Add `--fullclean` (`-F`) the first time you build
a board, after switching boards, and after changing memory settings in the
`sdkconfig.defaults*` files: PlatformIO otherwise keeps a stale generated linker
script, and a P4 built that way boot-loops. The script says so when it applies.

Settings shared by every board are in `sdkconfig.defaults`; ESP-IDF layers
`sdkconfig.defaults.esp32p4` or `sdkconfig.defaults.esp32s3` on top for the chip
being built. Boards on the same chip are told apart by the "Board" choice in
`main/Kconfig.projbuild`; the Wio build selects it in `sdkconfig.pio.wio.defaults`
the Tanmatsu build in `sdkconfig.pio.tanmatsu.defaults`, the Tab5 build in
`sdkconfig.pio.tab5.defaults` and the Cardputer-Adv build (which also turns
PSRAM off and picks the 8 MB partition table) in
`sdkconfig.pio.cardputer-adv.defaults`, and the Waveshare LR1121 build (with
the OLED's bitmap fonts) in `sdkconfig.pio.waveshare-lr1121.defaults`.

The script runs `pio` against a separate core directory (`~/.platformio-p4`), so
the pioarduino platform this project needs cannot be replaced by the
`espressif32` versions other projects resolve. It also builds outside the source
tree, because ESP-IDF refuses a build directory whose path contains a space.

Plain `idf.py build` against an ESP-IDF v5.5.4+ checkout works too.

### CardputerZero

```sh
./scripts/build-cardputer-zero.sh --deb   # arm64 build + .deb in Docker -> dist/
./scripts/build-cardputer-zero.sh --sim   # desktop simulator (SDL window), native
```

The device build runs in a Debian trixie arm64 container
(`linux/docker/Dockerfile`), so it needs Docker but no cross toolchain. The
simulator needs CMake, Ninja, pkg-config and SDL2, Opus, libcurl and cJSON
(Homebrew on macOS), and runs as `linux/build/sim/scheff-zello` in the same
resizable window as the device's desktop mode.

### CI and releases

GitHub Actions (`.github/workflows/`):

- **Build** runs the host tests and builds every board from a clean checkout on
  each push and pull request to `main`; the factory images are kept as run
  artifacts.
- **Release** runs the host tests, builds every board with the new version
  (keeping each board's `firmware.elf` as a 90-day debug-symbols artifact),
  commits `VERSION`, signs the over-the-air images, tags `vX.Y.Z` and
  publishes the images and signatures as a GitHub
  release with `RELEASE_NOTES.md` as its notes. It then builds the
  CardputerZero `.deb` from the tag, attaches it, submits it to the
  CardputerZero App Store, and redeploys the site.
  `recreate` replaces a version that is already released.

Cut a release with `scripts/release.sh`. It asks for the version, drafts
`RELEASE_NOTES.md` with Claude (`ANTHROPIC_API_KEY` or the `claude` CLI) from
the changes since the last tag, lets you accept, edit or reject it, commits
and pushes it, and dispatches **Release**. `--notes-only` just writes the
notes; `--use-committed-notes` publishes them as they stand; `--force`
re-cuts an existing version. The firmware embeds `RELEASE_NOTES.md` and shows
it under Settings > Release notes, so the device and the release say the same
thing.

- **App Store** opens the pull request on `CardputerZero/packages` with
  `czdev publish`, after every release or by hand for a released tag
  (`gh workflow run app-store.yml -f tag=v5.0.1`). It signs in with the `store`
  environment's `CZDEV_CREDENTIALS` secret, the maintainer's
  `~/.czdev/credentials`. If that token is revoked, run `czdev login`, then
  `gh secret set CZDEV_CREDENTIALS --env store < ~/.czdev/credentials`.
- **Pages** publishes `site/` with the latest release's images and an
  esp-web-tools manifest per board (from `site/devices.json`).
  `scripts/build-site.py` splits each image around its data partitions so the
  web flasher leaves NVS and the channel store alone (it does write the blank
  `otadata`, so the freshly flashed app is the one that boots).

`scripts/package-firmware.py` copies a build's merged `firmware.factory.bin`
to `dist/` after checking its bootloader and partition table offsets, and the
bare `firmware.bin` as `scheff-zello-<env>-ota.bin` for over-the-air updates
(see [Over-the-air updates](#over-the-air-updates)).

## Setting it up

Three steps, and each one can be done on the screen **or** in the browser — the
other side follows along.

On first boot the device brings up an open Wi-Fi hotspot named
`Scheff-XXXX`. Join it and open `http://192.168.4.1`; there is deliberately no
captive portal, so nothing pops up or takes over the phone's browser. Once the
device is on your network, open `http://<device-ip>` instead; the address is
shown at the bottom of every setup screen. The hotspot shuts down as soon as the
station link gets an IP.

### 1. Wi-Fi

Scan and tap a network, or type the SSID. The device saves the credentials and
reboots once the join succeeds.

### 2. Zello account

|                     | Zello (zello.io)                | Zello Work                   |
| ------------------- | ------------------------------- | ---------------------------- |
| Username / password | yes                             | yes                          |
| Developer token     | **required**                    | not used                     |
| Network name        | not used                        | **required** (the subdomain) |
| Endpoint            | `wss://zello.io/ws`             | `wss://zellowork.io/ws/<network>` |

The public network requires a **developer token**: a JWT you issue at
[developers.zello.com](https://developers.zello.com). It is far too long to type
on a touch keyboard, so paste it into the web config — the account form on the
device says so rather than pretending otherwise.

Neither the password nor the token is ever sent back to the browser. The page
only learns whether one is stored, and leaving either field blank keeps what is
already saved.

### 3. Channel

Zello has no public channel directory to download, so the channel list is your
own: names you add here, plus every channel a successful sign-in confirms.
Names are matched **exactly**, including spaces and capitals. Favorites sort to
the top, then channels by how often you have joined them.

## Using it

The home screen is also the talk screen:

- **Hold the big button** (or the board's talk button) to talk. It is green when the
  channel is yours, red with the talker's name while someone else holds it, and
  amber while the server is allocating the stream. Zello is half duplex, so a
  press is ignored while someone else is talking.
- Turn on **tap to talk** in the web config's Audio section if holding a button
  through a long call is awkward; the same press then toggles transmit.
- The level meter follows the microphone while transmitting and the speaker
  otherwise.
- Channel activity — who joined, who is talking, text messages, errors — scrolls
  in the panel above the volume slider, and in the browser under *Channel
  activity*. An incoming text message also beeps.
- **Text messages** go to the channel from the *Message the channel* field under the
  activity panel: type, then **Send** (or Enter). On the touch-only boards
  (T-Display-P4, Wio Tracker L2, Tab5) tapping the field opens the on-screen keyboard,
  which hides the talk controls until it closes; on the T-Deck and Tanmatsu just
  start typing on the home screen (on the T-Deck a leading Space still talks). The browser's *Channel activity* can send
  them too.

### Screensaver

After 2 minutes untouched (once set up), or a tap on the board's screen button,
the screen shows the Scheff logo bouncing slowly round it, carrying the Zello
status on one line: the channel and how many are listening, or who is
talking. Audio keeps playing. After 10 more minutes the screen goes dark.

- **Hold the screen button 2 s** to get back to where you were. A tap does
  nothing while the screensaver is up, and lights it again from a dark screen,
  so a pocket can't wake it.
- Push-to-talk is ignored while the screensaver is up or the screen is dark.
- The screen button is **BOOT** on the T-Display-P4, **Wake** on the Wio
  Tracker L2 and **Power** on the Tanmatsu; the T-Deck uses a held trackball
  click (or any key to wake), and the Tab5 a touch on the screensaver, where
  a **double tap** wakes it too.

## Backup and restore

*Backup* in the web config writes one YAML file holding **every** setting and
the whole channel list:

```yaml
# Scheff for Zello backup: every setting and the channel list.
scheff-backup: 1
settings:
  network: "consumer"
  username: "n0call"
  password: "..."
  auth_token: "eyJ..."
  work_network: ""
  channel: "My Channel"
  wifi_ssid: "HomeWiFi"
  wifi_pass: "..."
  volume: 70
  mic_gain: 30
  auto_connect: true
  ptt_latch: false
  vibrate: "medium"
channels:
  - name: "My Channel"
    desc: "Weekend net"
    favorite: true
    uses: 12
```

Download it, or write it to a microSD card as `scheff-zello-backup.yaml`. It is
safe to edit by hand: a file may leave out `settings` or `channels` (or any
single setting), and whatever it leaves out stays as it is on the device; an
empty `channels: []` leaves the list alone too. Import reports the line number
of anything it cannot read and then changes nothing. Old XML backups
(`zello-p4-backup.xml`, from before the rename) still import. Restoring a backup with different Wi-Fi
credentials reconnects on the spot.

On the device, **Settings → Backup** has *Back up* (writes
`scheff-zello-backup.yaml` to the card) and *Restore* (asks before importing
the newest backup on the card). A device that isn't set up yet, after an erase
say, offers that newest backup by itself at startup.

**The backup contains your Wi-Fi password, your Zello password and your
developer token in clear text.** Store it accordingly.

## Serial console

115200 baud, `scheff>` prompt. `help` lists everything; the useful ones:

```
status                      Wi-Fi, sign-in state, channel, packet counts
set                         show every setting
set <key> <value>           change one and save it to NVS
wifi <ssid> [password]      join and save a network
login / logout              sign in to Zello now, or disconnect
channel [<name>]            show or join a channel
channels [<filter>]         list the saved channels
ptt [on|off]                toggle transmit
text <message>              send a text message to the channel
log                         recent channel activity
loopback [on|off]           mic to speaker, for audio bring-up
crash [test]                last reset reason and crash reports; 'test' crashes on purpose
```

`set auth_token <jwt>` works, and the console's line limit is sized for one.

## How it fits together

| File | What it does |
| ---- | ------------ |
| `app_main.c` | Boot order: settings, board, display, audio, Zello, Wi-Fi, web, UI, console |
| `board.c` | XL9535 I/O expander: the audio, C6, SD and display power rails; BQ27220 fuel gauge |
| `display.c` | RM69A10 AMOLED over MIPI-DSI, GT9895 touch, LVGL port |
| `audio.c` | ES8311 at 16 kHz mono, 60 ms frames, capture callback and a jitter-buffered playback task |
| `opus_codec.c` | The Opus encoder/decoder pair and Zello's codec header |
| `zello_client.c` | The Channels API: WebSocket, logon, channel status, audio streams both ways |
| `net_wifi.c` | ESP-Hosted bring-up, station, scan/join, the setup hotspot, SNTP |
| `channel_list.c` | The saved channels, as XML on the internal FAT partition |
| `settings.c` | NVS-backed settings, one table describing every field |
| `onboard.c` | The three onboarding steps, shared by the screen and the browser |
| `crash_report.c` | Crash-surviving log ring, core dump and disconnect reports to microSD |
| `web_config.c` | HTTP API, the setup hotspot's lifetime, backup export/import |
| `ui*.c` | LVGL screens: Wi-Fi, account, channels, home/talk, the screensaver |
| `saver_logo.c` | The screensaver's logo, generated from `linux/packaging/icon.svg` by `scripts/make_saver_logo.py` |
| `xml_util.c` | The little XML the stored channel list (and old XML backups) need |
| `yaml_util.c` | The little YAML the backup file needs |

### Audio and the protocol

Transmit is fixed at **16 kHz mono Opus in 60 ms packets** at 24 kbit/s, which
is what the codec header advertises in `start_stream`. Receive is not fixed: the
decoder is created at 16 kHz and libopus resamples whatever the sender used, so
a phone streaming at 8 or 24 kHz plays back correctly with nothing extra here.

Voice packets are Zello's binary frames — one type byte, a big-endian stream id
and packet id, then the Opus payload. Both codec directions run on their own
tasks with room for Opus's stack use, so neither the capture task nor the
WebSocket task ever waits on the codec.

Playback buffers two packets (120 ms) before starting and re-buffers when it
drains, which is the usual trade between latency and Wi-Fi jitter.

### libopus

`components/opus/` is libopus 1.4 as an ESP-IDF component: an unmodified subset
of the upstream release with the x86/ARM/MIPS intrinsics, tests and demo tools
removed, built fixed-point (the P4's FPU is single precision, and SILK's float
path leans on doubles). Nothing in the sources is patched, so a newer libopus
drops in by repeating that trim and refreshing the file lists in its
`CMakeLists.txt`.

### Storage

```
nvs       0x9000    24K  settings
otadata   0xF000     8K  which app slot boots
ota_0     0x20000  5.9M  application (~2.0-2.4 MB used)
storage   0x610000   4M  FAT, mounted at /data: zello-channels.xml
coredump  0xA10000 256K  ESP-IDF core dump from the last crash
ota_1     0xA50000 5.7M  the other app slot, for over-the-air updates
```

NVS, storage and the core dump sit where the older single-app layout had
them, so moving to this layout keeps the settings and the channel list.

### Over-the-air updates

Settings > About and the web config's **Firmware update** section show the
installed version and check this repository's GitHub releases (20 s after
Wi-Fi comes up, then daily, or on demand). Installing is always a tap or a
click: the device downloads `scheff-zello-<board>-ota.bin` from the latest
release straight from GitHub over HTTPS into the spare app slot, checks its
ECDSA P-256 signature (`.sig`) against the public key built in
(`main/ota_signing_pubkey.h`) and only then boots it. An image that doesn't
stay up for 30 s is rolled back by the bootloader. Settings and channels are
kept. The CardputerZero updates from its app store instead.

A device still on the old single-app layout says so and needs one USB or web
flash of a release first; after that, updates arrive over the air.

The signing key is `ota_signing_key.pem` at the repository root (git-ignored;
back it up). The **Release** workflow reads it from the `OTA_SIGNING_KEY`
secret of the `release` environment, signs each `-ota.bin`, checks the
signature against the committed public key, and refuses to release without
it. Changing keys means regenerating `main/ota_signing_pubkey.h`
(`openssl ec -in ota_signing_key.pem -pubout`), and devices on the old key
need one USB flash.

### Crash and disconnect reports

Every log line is also kept in a RAM ring buffer that survives a panic or
watchdog reset. After a crash, watchdog or brownout reset, the next boot writes
to the microSD card's `crash/` folder:

- `NNNN-crash.txt`: reset reason, firmware and ELF SHA256, panic reason,
  crashed task and backtrace/registers, and the log leading up to the reset
- `NNNN-core.elf`: the raw core dump, decoded against the matching build's
  `firmware.elf` with `esp-coredump info_corefile -c NNNN-core.elf firmware.elf`

An unexpected drop of a signed-in Zello session (or the server closing it) writes
`NNNN-disconnect.txt` with the socket/TLS error details and the recent log; at
most one every 30 s and 50 per boot. The web config's **Crash reports** section lists
the files on the card and downloads or deletes them, so the card can stay in. With no card in, the core dump stays in
flash until `crash` or the next report saves it.

## Licence

GPL-3.0-only; see `LICENSE`. The vendored dependencies
keep their own: `components/opus/` is libopus under its BSD licence
(`components/opus/COPYING`), and `third_party/esp_hosted/` is Espressif's
ESP-Hosted-MCU under Apache 2.0.
