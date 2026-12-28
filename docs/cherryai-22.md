# ESP32-S3-AI-2 CherryAI-22 Board

The ESP32-S3-AI-2 CherryAI-22 is a battery-powered Wi-Fi voice assistant board
built around an ESP32-S3 module with 16 MB flash and 8 MB PSRAM. It uses a
240×240 ST7789 SPI panel, an ES8311/ES7210 codec pair with a hardware echo
reference on ES7210 MIC3, three push buttons, a PWM status LED and a battery
gauge on ADC1.

| Item | Value |
| --- | --- |
| Board type | `CONFIG_BOARD_TYPE_CHERRYAI_22` (`BOARD_DIR "cherryai-22"`) |
| Reported type | `cherryai-22` |
| Display name | `CherryAI-22` (shown on the boot screen as `CherryAI-22/<version>`) |
| Build variant | `cherryai-22` |
| Target | `esp32s3`, ESP-IDF v6.1 (repository minimum v6.0.1) |
| Module | ESP32-S3-AI-2-BOARD v2.0 (ESP32-S3R8 + ES8311 + ES7210 + LPA2103A + LGS4056HDA) |
| Network | Wi-Fi only (`WifiBoard`) |

## Differences from CherryAI

The audio codec chips (ES8311 + ES7210), I2S/I2C pins, 16 kHz sample rates,
battery ADC and charge-detect pins are inherited from the `cherryai` board.
Everything else is wired or behaves differently, which is why this board has
its own identity instead of reusing `cherryai`:

### Pin changes

| Function | `cherryai` | CherryAI-22 |
| --- | --- | --- |
| Boot button (middle) | GPIO1 | GPIO5 |
| Volume up | GPIO18 | GPIO4 |
| Volume down | GPIO2 | GPIO1 |
| Status LED | GPIO17 | GPIO2 (active low) |
| LCD DC | GPIO16 | GPIO10 |
| LCD CS | GPIO15 | GPIO11 |
| LCD SCLK | GPIO7 | GPIO12 |
| LCD MOSI | GPIO6 | GPIO13 |
| LCD RST | GPIO5 | GPIO14 |
| LCD backlight | GPIO4 | GPIO8 |
| I2S MCLK / WS / BCLK / DIN / DOUT | 40 / 45 / 39 / 21 / 48 | same |
| Codec I2C SDA / SCL | 38 / 47 | same |
| Power amplifier enable | 46 | same |
| Charge status / complete | 41 / 42 | same |
| Battery ADC | GPIO3 (ADC1 channel 2) | same |

`cherryai` also declares light-sensor and PWM-light pins (LIGHT_RX 12,
LIGHT_TX 13, PWM_LED 11, PWM_LED_UART 10) that are unused; CherryAI-22 does not
carry those definitions.

### Behavior changes

1. **Display timing**: `cherryai` runs the ST7789 at 80 MHz in SPI mode 3;
   CherryAI-22 runs at 20 MHz in SPI mode 0 and explicitly calls
   `esp_lcd_panel_disp_on_off(true)`.
2. **Dedicated audio codec**: `CherryAi22AudioCodec` replaces `BoxAudioCodec`.
   It keeps the 4-slot ES7210 TDM stream, mixes MIC1 and MIC2 into one mono
   microphone in the driver, appends ES7210 MIC3 as the 0 dB hardware reference
   (`MR` output), and mutes input for 100 ms after `EnableInput()` to suppress
   the ES7210 power-on pop. `CHERRYAI_22_AUDIO_PEAK_DEBUG` is available for
   diagnostics. `cherryai` uses `BoxAudioCodec` directly with no mix or warm-up
   mute.
3. **Device-side AEC enabled by default**: `config.json` sets
   `CONFIG_USE_DEVICE_AEC=y` and `BOARD_TYPE_CHERRYAI_22` is in the
   `USE_DEVICE_AEC` dependency list; `cherryai` does not enable it by default.
4. **Breathing status LED**: GPIO2 is driven by LEDC timer 1 / channel 1
   (avoiding the backlight's timer 0 / channel 0) with a 2 s breathing cycle;
   `cherryai` toggles GPIO17 once per second.
5. **Button behavior**: on CherryAI-22 the middle button enters Wi-Fi config
   on a click while starting, records while held and plays back on release in
   config mode, and toggles chat otherwise; `StartListening`/`StopListening`
   are only emitted in config-related states. `cherryai` always starts/stops
   listening on press/release. Volume button behavior is identical.
6. **Boot version splash**: CherryAI-22 shows `小智 <version>` for
   `CHERRYAI_22_BOOT_VERSION_MS` (3000 ms) after the Wi-Fi manager is
   initialized and before the first connection attempt, and entering config
   mode during that window works. This relies on the shared
   `WifiBoard::OnBeforeWifiConnect()` hook and the "already in config mode, skip
   station connect" guard added to `TryWifiConnect()`. `cherryai` has no boot
   splash.
7. **Battery/charge reporting**: `cherryai` leaves `charging`/`discharging`
   unassigned when CHRG/DONE are both high; CherryAI-22 reports
   `charging=false, discharging=true` and handles ADC read failures.
8. **Optional display self-test**: `CHERRYAI_22_DISPLAY_SELFTEST` (default 0)
   draws solid colors, bars and 20-row chunks before LVGL starts for panel or
   cable diagnostics.
9. **Board identity**: reported type `cherryai-22`, display name `CherryAI-22`,
   Kconfig `BOARD_TYPE_CHERRYAI_22`; it intentionally does not reuse
   `cherryai` so OTA cannot cross-flash the two boards.

## Pin map

### Display (ST7789, SPI3)

| Signal | GPIO |
| --- | --- |
| SPI clock | 12 |
| SPI MOSI | 13 |
| Chip select | 11 |
| Data/command | 10 |
| Reset | 14 |
| Backlight (PWM) | 8 |

The panel is 240×240 with no offsets, no mirroring and no axis swap. The
controller is driven at 20 MHz in SPI mode 0 with `invert_color` enabled and
RGB element order.

The backlight is a `PwmBacklight` on GPIO8 (active high, 25 kHz).

### Audio (ES8311 + ES7210)

| Signal | GPIO |
| --- | --- |
| Codec I2C SDA | 38 |
| Codec I2C SCL | 47 |
| I2S MCLK | 40 |
| I2S BCLK | 39 |
| I2S WS / LRCK | 45 |
| I2S DIN (mic data) | 21 |
| I2S DOUT (speaker data) | 48 |
| Power amplifier enable | 46 |

Capture and playback both run at 16 kHz. The board uses the dedicated
`CherryAi22AudioCodec` because two microphones (ES7210 MIC1 and MIC2) are mixed
into one mono microphone and ES7210 MIC3 is wired as the hardware playback
reference. The ES7210 is read as a full 4-slot TDM stream
(`slot0=MIC1, slot1=MIC3, slot2=MIC2, slot3=MIC4`) and the driver outputs
`[microphone, reference]` (`MR`), which keeps both microphones effective during
wake word, chat and recording. A short input warm-up mute removes the power-on
pop when the ES7210 is enabled.

With `CONFIG_USE_DEVICE_AEC=y`, device-side AEC uses the MIC3 hardware
reference for realtime conversation and barge-in.

### Buttons, LED and power

| Signal | GPIO | Notes |
| --- | --- | --- |
| Boot button (SW4, middle) | 5 | Click enters Wi-Fi config while starting; press-and-hold talks in config mode |
| Volume up (SW3, left) | 4 | Click ±10, long press to 100 |
| Volume down (SW2, right) | 1 | Click ±10, long press to mute |
| Status LED (LED2, blue) | 2 | Active low; LEDC PWM breathing (2 s period, LEDC timer 1 / channel 1) |
| Battery ADC | 3 | ADC1 channel 2, 12 dB attenuation, 1:2 divider |
| Charging status | 41 | LGS4056HDA CHRG, low while charging |
| Charge complete | 42 | LGS4056HDA DONE, low when charging has finished |

The battery voltage is sampled through a 1:2 divider (×3 scaling) and mapped
onto a 3.0–4.2 V range. Calibration relies on eFuse values, so on an
uncalibrated chip the reported percentage is `-1`.

At boot the screen shows `小智 <version>` for `CHERRYAI_22_BOOT_VERSION_MS`
(3000 ms default) after the Wi-Fi manager is initialized and before the first
connection attempt; pressing the middle button during this window enters Wi-Fi
configuration mode. In config mode the middle button records while held and
plays back on release.

## Building

```sh
. $IDF_PATH/export.sh          # ESP-IDF v6.1
python3 scripts/build.py cherryai-22 --name cherryai-22 --language zh-CN
```

The build writes `build/xiaozhi.bin` and `build/merged-binary.bin`; flashing
targets are described in `build/flash_args`.

## OTA identity

The board reports `cherryai-22`. Do not change `type` in `config.json` or reuse an
existing board identity: OTA compares the reported type, and a mismatch lets a
firmware update replace this image with one built for different hardware. If
the OTA server is configured for a board type, it must be updated to
`cherryai-22` as well.
