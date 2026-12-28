# ESP32-S3-AI-2 CherryAI-22 开发板

ESP32-S3-AI-2 CherryAI-22 是一款电池供电的 Wi-Fi 语音助手开发板，采用
16 MB Flash + 8 MB PSRAM 的 ESP32-S3 模组，配 240×240 ST7789 SPI 屏、ES8311/ES7210
音频编解码方案（ES7210 MIC3 为硬件回采）、三个按键、PWM 状态灯，以及一路 ADC 电池检测。

| 项目 | 取值 |
| --- | --- |
| 板型宏 | `CONFIG_BOARD_TYPE_CHERRYAI_22`（`BOARD_DIR "cherryai-22"`） |
| 上报类型 | `cherryai-22` |
| 显示名称 | `CherryAI-22`（开机屏幕显示为 `CherryAI-22/<版本>`） |
| 构建变体 | `cherryai-22` |
| 目标芯片 | `esp32s3`，ESP-IDF v6.1（仓库最低要求 v6.0.1） |
| 模组 | ESP32-S3-AI-2-BOARD v2.0（ESP32-S3R8 + ES8311 + ES7210 + LPA2103A + LGS4056HDA） |
| 联网方式 | 仅 Wi-Fi（继承 `WifiBoard`） |

## 与 CherryAI 的差异

音频编解码芯片（ES8311 + ES7210）、I2S/I2C 引脚、16 kHz 采样率、电池 ADC 和
充电检测引脚沿用 `cherryai` 板；其余接线和行为都有变化，因此本板使用独立板型，
不复用 `cherryai`：

### 引脚变化

| 功能 | `cherryai` | CherryAI-22 |
| --- | --- | --- |
| Boot 按键（中） | GPIO1 | GPIO5 |
| 音量加 | GPIO18 | GPIO4 |
| 音量减 | GPIO2 | GPIO1 |
| 状态灯 LED | GPIO17 | GPIO2（低电平点亮） |
| LCD DC | GPIO16 | GPIO10 |
| LCD CS | GPIO15 | GPIO11 |
| LCD SCLK | GPIO7 | GPIO12 |
| LCD MOSI | GPIO6 | GPIO13 |
| LCD RST | GPIO5 | GPIO14 |
| LCD 背光 | GPIO4 | GPIO8 |
| I2S MCLK / WS / BCLK / DIN / DOUT | 40 / 45 / 39 / 21 / 48 | 相同 |
| 编解码器 I2C SDA / SCL | 38 / 47 | 相同 |
| 功放使能 | 46 | 相同 |
| 充电状态 / 充满 | 41 / 42 | 相同 |
| 电池 ADC | GPIO3（ADC1 通道 2） | 相同 |

`cherryai` 还声明了未使用的光敏 UART 和 PWM 灯引脚（LIGHT_RX 12、LIGHT_TX 13、
PWM_LED 11、PWM_LED_UART 10）；CherryAI-22 没有这些定义。

### 行为变化

1. **屏幕时序**：`cherryai` 使用 SPI 模式 3、80 MHz；CherryAI-22 使用 SPI 模式 0、
   20 MHz，并显式调用 `esp_lcd_panel_disp_on_off(true)`。
2. **专用音频 codec**：`CherryAi22AudioCodec` 替代 `BoxAudioCodec`，保留 ES7210 4 时隙
   TDM，驱动层将 MIC1+MIC2 平均成一路麦克风，并附上 ES7210 MIC3 的 0 dB 硬件回采
   （`MR` 输出）；`EnableInput()` 后静音 100 ms 以消除 ES7210 开启瞬间的“噗”声；
   保留 `CHERRYAI_22_AUDIO_PEAK_DEBUG` 诊断开关。`cherryai` 直接使用 `BoxAudioCodec`，
   无混麦和 warm-up mute。
3. **默认开启设备端 AEC**：`config.json` 设置 `CONFIG_USE_DEVICE_AEC=y`，
   `BOARD_TYPE_CHERRYAI_22` 已加入 `USE_DEVICE_AEC` 依赖列表；`cherryai` 默认未开启。
4. **呼吸状态灯**：GPIO2 由 LEDC 定时器 1 / 通道 1 驱动（避开背光的定时器 0 / 通道 0），
   2 秒呼吸周期；`cherryai` 是 GPIO17 每秒翻转。
5. **按键行为**：CherryAI-22 中键：启动态单击进配网，配网态按住录音/松开回放，其余单击
   切换对话；`StartListening`/`StopListening` 只在配网相关状态触发。`cherryai` 按下/松开
   无条件启停聆听。音量键行为一致。
6. **开机版本号**：CherryAI-22 在 WiFi 管理器初始化后、首次连接前显示“小智 <版本>”
   并停留 `CHERRYAI_22_BOOT_VERSION_MS`（默认 3000 ms），期间可直接按中键进配网。
   该功能依赖公共 `WifiBoard::OnBeforeWifiConnect()` 钩子及 `TryWifiConnect()` 中
   “已处于配网模式则跳过 StartStation”的保护；`cherryai` 无开机版本号提示。
7. **电量/充电上报**：`cherryai` 在 CHRG/DONE 都为高时未给 `charging`/`discharging`
   赋值；CherryAI-22 明确上报 `charging=false, discharging=true`，并处理 ADC 读取失败。
8. **可选屏幕自检**：`CHERRYAI_22_DISPLAY_SELFTEST`（默认 0）在进入 LVGL 之前绘制纯色、
   竖条和 20 行分块图案，用于排查屏幕/排线故障。
9. **板型身份**：上报类型 `cherryai-22`、显示名 `CherryAI-22`、Kconfig
   `BOARD_TYPE_CHERRYAI_22`；不复用 `cherryai` 以避免 OTA 串板。

## 引脚定义

### 显示屏（ST7789，SPI3）

| 信号 | GPIO |
| --- | --- |
| SPI 时钟 | 12 |
| SPI MOSI | 13 |
| 片选 CS | 11 |
| 数据/命令 DC | 10 |
| 复位 RST | 14 |
| 背光（PWM） | 8 |

屏幕分辨率为 240×240，无偏移、无镜像、不交换 XY。驱动芯片工作在 SPI 模式 0、
20 MHz，开启 `invert_color` 并使用 RGB 元素顺序。

背光由 GPIO8 上的 `PwmBacklight` 控制（高电平有效，25 kHz）。

### 音频（ES8311 + ES7210）

| 信号 | GPIO |
| --- | --- |
| 编解码器 I2C SDA | 38 |
| 编解码器 I2C SCL | 47 |
| I2S MCLK | 40 |
| I2S BCLK | 39 |
| I2S WS / LRCK | 45 |
| I2S DIN（麦克风数据） | 21 |
| I2S DOUT（扬声器数据） | 48 |
| 功放使能 PA | 46 |

录音与播放均为 16 kHz。本板使用专用的 `CherryAi22AudioCodec`：两路麦克风
（ES7210 MIC1、MIC2）在驱动层混合成一路单麦，ES7210 MIC3 接的是 ES8311 的硬件
播放回采。ES7210 按完整 4 时隙 TDM 读取（`slot0=MIC1, slot1=MIC3, slot2=MIC2, slot3=MIC4`），
驱动输出 `[麦克风, 参考]`（`MR`），保证两路麦克风在唤醒、对话和录音中都生效。
输入开启后会做短暂静音（默认 100 ms），消除 ES7210 使能瞬间的“噗”声。

启用 `CONFIG_USE_DEVICE_AEC=y` 后，设备端 AEC 使用 MIC3 硬件回采，支持自然对话与随时打断。

### 按键、指示灯与电源

| 信号 | GPIO | 说明 |
| --- | --- | --- |
| Boot 按键（SW4，中间） | 5 | 启动阶段单击进入配网；配网模式下按住录音、松开回放 |
| 音量加（SW3，左） | 4 | 单击步进 ±10，长按到 100 |
| 音量减（SW2，右） | 1 | 单击步进 ±10，长按静音 |
| 状态灯（LED2，蓝） | 2 | 低电平点亮；LEDC PWM 呼吸灯（2 s 周期，LEDC timer 1 / channel 1） |
| 电池 ADC | 3 | ADC1 通道 2，12 dB 衰减，1:2 分压 |
| 充电状态 | 41 | LGS4056HDA CHRG，充电中为低电平 |
| 充满状态 | 42 | LGS4056HDA DONE，充满为低电平 |

电池电压经 1:2 分压（`*3` 换算）后按 3.0–4.2 V 区间换算成电量百分比。校准依赖 eFuse
数据，未烧录校准值的芯片只能返回 `-1`。

开机时会在 WiFi 管理器初始化之后、首次连接之前，在屏幕顶部显示“小智 <版本>”并停留
`CHERRYAI_22_BOOT_VERSION_MS`（默认 3000 ms）；停留期间按中键可直接进入配网。
配网模式下中间键改为按住录音、松开回放。

## 编译

```sh
. $IDF_PATH/export.sh          # ESP-IDF v6.1
python3 scripts/build.py cherryai-22 --name cherryai-22 --language zh-CN
```

产物为 `build/xiaozhi.bin` 与 `build/merged-binary.bin`，各分区的烧写地址见
`build/flash_args`。

## OTA 身份

本板上报的板型为 `cherryai-22`。请勿修改 `config.json` 中的 `type`，也不要复用
其他板型的身份：OTA 会比较上报的板型，不匹配会导致固件被替换为其他硬件的固件。
如果 OTA 服务器按板型配置，也需要同步改为 `cherryai-22`。
