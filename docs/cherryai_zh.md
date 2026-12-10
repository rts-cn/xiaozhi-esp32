# ESP32-S3-AI-2 CherryAI 开发板

ESP32-S3-AI-2 CherryAI（早期版本称为格子派 ESP32-S3 AI-2）是一款电池供电的
Wi-Fi 语音助手开发板，采用 16 MB Flash + 8 MB PSRAM 的 ESP32-S3 模组，配
240×240 ST7789 SPI 屏、独立的 ES8311/ES7210 音频编解码方案、三个按键，以及
一路 ADC 电池检测。

| 项目 | 取值 |
| --- | --- |
| 板型宏 | `CONFIG_BOARD_TYPE_CHERRYAI`（`BOARD_DIR "cherryai"`） |
| 上报类型 | `cherryai` |
| 显示名称 | `CherryAI`（开机屏幕显示为 `CherryAI/<版本>`） |
| 唤醒词 | `您好小智`（MultiNet 自定义唤醒词，拼音 `nin hao xiao zhi`） |
| 构建变体 | `cherryai` |
| 目标芯片 | `esp32s3`，ESP-IDF v6.1（仓库最低要求 v6.0.1） |
| 模组 | ESP32-S3-WROOM-1-N16R8，16 MB Flash，8 MB Octal PSRAM |
| 联网方式 | 仅 Wi-Fi（继承 `WifiBoard`） |
| 分区表 | `partitions/v2/16m.csv`（OTA A/B，8 MB `assets`） |

## 引脚定义

### 显示屏（ST7789，SPI3）

| 信号 | GPIO |
| --- | --- |
| SPI 时钟 | 4 |
| SPI MOSI | 5 |
| 片选 CS | 7 |
| 数据/命令 DC | 6 |
| 复位 RST | 15 |
| 背光（PWM） | 9 |

屏幕分辨率为 240×240，无偏移、无镜像、不交换 XY。驱动芯片工作在 SPI 模式 3、
80 MHz，开启 `invert_color` 并使用 RGB 元素顺序，与厂家实际装配的屏一致。

背光由 GPIO9 上的 `PwmBacklight` 控制（高电平有效，25 kHz），因此支持亮度调节，
而不是简单的开关控制。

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

录音与播放均为 16 kHz。板级代码使用 `BoxAudioCodec` 并启用
`AUDIO_INPUT_REFERENCE`：ES7210 提供麦克风通道，ES8311 提供回声消除所需的
参考通道。

### 按键、指示灯与电源

| 信号 | GPIO | 说明 |
| --- | --- | --- |
| Boot 按键 | 0 | 启动阶段单击进入配网；按住说话 |
| 第二 Boot 按键 | 2 | 与 Boot 按键行为一致 |
| 音量加 | 18 | 单击步进 ±10，长按到 100 |
| 音量减 | 8 | 单击步进 ±10，长按静音 |
| 状态灯 | 13 | 由 1 秒电池定时器驱动 |
| 电池 ADC | 3 | ADC1 通道 2，12 dB 衰减，1:2 分压 |
| 充电状态 | 41 | 接入充电器时为低电平 |
| 充满状态 | 14 | 充电完成时为低电平 |
| 4G 模组电源 | 17 | 本 Wi-Fi 版本保持拉低（关闭） |
| 4G 模组串口 | RX 42 / TX 1 | 预留给 ML307 版本 |
| 耳机检测 | 16 | 插入耳机时为低电平 |
| PWM 灯输出 | 11 | `config.h` 已定义，板级代码未使用 |
| 灯控串口 | TX 10 | `config.h` 已定义，板级代码未使用 |

电池电压经 1:2 分压后按 3.0–4.2 V 区间换算成电量百分比。校准依赖 eFuse
数据，未烧录校准值的芯片只能返回 `-1`。

## 编译

```sh
. $IDF_PATH/export.sh          # ESP-IDF v6.1
python3 scripts/build.py cherryai --name cherryai --language zh-CN \
    --wake-word custom \
    --custom-wake-word "nin hao xiao zhi" \
    --custom-wake-word-display "您好小智"
```

产物为 `build/xiaozhi.bin` 与 `build/merged-binary.bin`，各分区的烧写地址见
`build/flash_args`。

## 烧写

该板只引出了 ESP32-S3 的原生 USB-Serial/JTAG，没有 UART 桥接芯片。因此
`config.json` 把控制台切到了 USB-Serial/JTAG，日志与烧写共用同一个串口。

```sh
python -m esptool --chip esp32s3 -p /dev/ttyACM0 -b 460800 \
    --before default-reset --after hard-reset \
    write-flash "@build/flash_args"

python3 -m serial.tools.miniterm /dev/ttyACM0 115200   # 可选：查看日志
```

有两点这块板特有的注意事项：

- **烧写后必须冷启动。** esptool 通过 USB-Serial/JTAG 的调制解调器控制线发出的
  EN 复位脉冲在这块板上并不可靠，烧写完成后芯片可能停留在 ROM 下载模式，表现为
  "固件刷进去了但没运行"。此时拔掉 USB、电源开关断开几秒再上电即可。
- **进入下载模式。** 按住 `BOOT` 键（GPIO0）再上电，随后松开，可强制进入 ROM
  下载模式。当前固件崩溃、USB 控制端点无响应时，这也是唯一的恢复方式。

## OTA 标识

本板上报的板型为 `cherryai`。请勿修改 `config.json` 中的 `type`，也不要复用
其他板型的标识：OTA 会比较上报类型，标识不一致时你的自定义固件可能被与硬件
不匹配的官方固件覆盖。如果 OTA 服务器按板型下发固件，需要同步把服务器上的
板型改为 `cherryai`。
