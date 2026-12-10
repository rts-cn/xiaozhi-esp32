# ESP32-S3-AI-2 CherryAI Board

The ESP32-S3-AI-2 CherryAI (formerly shipped as the Gezipai ESP32-S3 AI-2)
is a battery-powered Wi-Fi voice assistant board built around an ESP32-S3
module with 16 MB flash and 8 MB PSRAM. It uses a 240×240 ST7789 SPI panel,
a separate ES8311/ES7210 codec pair, three push buttons, and a battery gauge
on ADC1.

| Item | Value |
| --- | --- |
| Board type | `CONFIG_BOARD_TYPE_CHERRYAI` (`BOARD_DIR "cherryai"`) |
| Reported type | `cherryai` |
| Display name | `CherryAI` (shown on the boot screen as `CherryAI/<version>`) |
| Wake word | `您好小智` (MultiNet custom wake word, pinyin `nin hao xiao zhi`) |
| Build variant | `cherryai` |
| Target | `esp32s3`, ESP-IDF v6.1 (repository minimum v6.0.1) |
| Module | ESP32-S3-WROOM-1-N16R8, 16 MB flash, 8 MB octal PSRAM |
| Network | Wi-Fi only (`WifiBoard`) |
| Partition table | `partitions/v2/16m.csv` (OTA A/B, 8 MB `assets`) |

## Pin map

### Display (ST7789, SPI3)

| Signal | GPIO |
| --- | --- |
| SPI clock | 4 |
| SPI MOSI | 5 |
| Chip select | 7 |
| Data/command | 6 |
| Reset | 15 |
| Backlight (PWM) | 9 |

The panel is 240×240 with no offsets, no mirroring and no axis swap. The
controller is driven at 80 MHz in SPI mode 3 with `invert_color` enabled and
RGB element order, which matches the panel fitted by the vendor.

The backlight is a `PwmBacklight` on GPIO9 (active high, 25 kHz), so
brightness is adjustable instead of being a simple on/off line.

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

Capture and playback both run at 16 kHz. The board instantiates
`BoxAudioCodec` with `AUDIO_INPUT_REFERENCE` enabled: the ES7210 provides the
microphone channels and the ES8311 feeds the reference channel used for echo
cancellation.

### Buttons, LED and power

| Signal | GPIO | Notes |
| --- | --- | --- |
| Boot button | 0 | Click enters Wi-Fi configuration while starting; press-and-hold talks |
| Second boot button | 2 | Mirrors the boot button |
| Volume up | 18 | Click ±10, long press to 100 |
| Volume down | 8 | Click ±10, long press to mute |
| Status LED | 13 | Driven by the 1 s battery timer |
| Battery ADC | 3 | ADC1 channel 2, 12 dB attenuation, 1:2 divider |
| Charging status | 41 | Low while a charger is attached |
| Charge complete | 14 | Low when charging has finished |
| 4G module power | 17 | Held low on this Wi-Fi-only build |
| 4G module UART | RX 42 / TX 1 | Reserved for the ML307 build |
| Earphone detect | 16 | Low when a headset is plugged in |
| PWM light output | 11 | Declared in `config.h`; unused by the board code |
| Light UART | TX 10 | Declared in `config.h`; unused by the board code |

The battery voltage is sampled through a 1:2 divider and mapped onto a
3.0–4.2 V range. Calibration relies on eFuse values, so on an uncalibrated
chip the reported percentage is `-1` and the voltage is reported as 0.

## Building

```sh
. $IDF_PATH/export.sh          # ESP-IDF v6.1
python3 scripts/build.py cherryai --name cherryai --language zh-CN \
    --wake-word custom \
    --custom-wake-word "nin hao xiao zhi" \
    --custom-wake-word-display "您好小智"
```

The build writes `build/xiaozhi.bin` and `build/merged-binary.bin`; flashing
targets are described in `build/flash_args`.

## Flashing

The board exposes the ESP32-S3 native USB-Serial/JTAG peripheral only; there
is no UART bridge. `config.json` therefore selects the USB-Serial/JTAG console
so the application log is available on the same port used for flashing.

```sh
python -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
    --before default-reset --after hard-reset \
    write-flash "@build/flash_args"

python3 -m serial.tools.miniterm /dev/ttyACM0 115200   # optional log view
```

Two board-specific quirks matter when flashing:

- **Power-cycle after flashing.** The EN reset pulse that esptool performs
  through the USB-Serial/JTAG modem-control lines is not wired reliably on
  this board. After a flash the chip can remain in ROM download mode, so the
  new firmware appears not to start. Unplug USB, switch the board off for a
  few seconds, then power it up again.
- **Download mode.** To force the ROM loader, hold the `BOOT` key (GPIO0)
  while the board is powered on, then release it. This is also the recovery
  path when the running image crashes and the USB control endpoint stops
  responding.

## OTA identity

The board reports `cherryai`. Do not change `type` in `config.json` or reuse an
existing board identity: OTA compares the reported type, and a mismatch lets a
firmware update replace this image with one built for different hardware. If
the OTA server is configured for a board type, it must be updated to
`cherryai` as well.
