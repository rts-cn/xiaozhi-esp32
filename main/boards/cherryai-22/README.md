# CherryAI-22（ESP32-S3-AI-2-BOARD v2.0）

基于 ESP32-S3-AI-2 模组（ESP32-S3R8 + ES8311 + ES7210 + LPA2103A 功放 + LGS4056HDA 充电）的语音开发板，
适配 xiaozhi-esp32（ESP-IDF 6.0.1+）。

## 硬件

| 功能 | GPIO | 说明 |
| --- | --- | --- |
| 按键 SW4（**中间**：配网 / 对话 / 打断） | GPIO5 | BOOT_BUTTON_GPIO；单击 ToggleChatState，未配网时单击进配网；配网模式下按住录音、松开回放 |
| 按键 SW3（**左侧**：音量加） | GPIO4 | VOLUME_UP_BUTTON_GPIO |
| 按键 SW2（**右侧**：音量减） | GPIO1 | VOLUME_DOWN_BUTTON_GPIO |
| BOOT 按键 SW6 / 复位 SW5 | GPIO0 / EN | 下载脚与硬件复位，软件未占用 |
| LCD ST7789 240x240 DC / CS | GPIO10 / GPIO11 | FPC1-7 / FPC1-8 |
| LCD SCLK / MOSI / RST | GPIO12 / GPIO13 / GPIO14 | FPC1-9 / FPC1-10 / FPC1-11，SPI3，mode 0，20 MHz |
| 背光 BLK | GPIO8 | IO8 -> R4(1k) -> Q1(MMST5551) 低边开关，高电平点亮，PWM 背光 |
| 状态灯 LED2（蓝） | GPIO2 | 阴极接 IO2，低电平点亮；LEDC PWM 呼吸灯（2 s 周期，渐亮 1 s + 渐暗 1 s） |
| 充电检测 CHRG / DONE | GPIO41 / GPIO42 | LGS4056HDA，低电平有效 |
| 电池电压 ADC | GPIO3 / ADC1_CH2 | 模组内部电池分压，软件 `*3` 换算，3.0~4.2V -> 0~100% |
| 麦克风 MIC1（CN5） | 模组内部 | ES7210 MIC1 差分输入 |
| 麦克风 MIC2（CN4） | 模组内部 | ES7210 MIC2 差分输入 |
| 音频 I2S / I2C / PA | 模组内部 | MCLK40 / WS45 / BCLK39 / DIN21 / DOUT48 / PA46 / SDA38 / SCL47 |

## 双麦克风与硬件回采

模组 v1.1 原理图：ES7210 的 MIC1/MIC2 接模组外两只咪头；ES8311 的 `OUTP/OUTN` 经 C19/C18 1uF 后，
由 C37/C38 1uF 耦合到 ES7210 的 `MIC3P/MIC3N`（pin31/pin32），构成硬件播放回采通路。
ES7210 选中 4 路 MIC 时进入 TDM 模式，4 个时隙顺序是：

```
slot0 = MIC1    slot1 = MIC3（硬件回采）    slot2 = MIC2    slot3 = MIC4（未连接）
```

板级 `CherryAi22AudioCodec`（`cherryai_22_audio_codec.h/.cc`）做法与官方 `BoxAudioCodec` 一致：

* 输入按完整 4 时隙 TDM 配置（`channel=4`、`channel_mask=0xF`）读取；
* 通道增益按物理 MIC 编号掩码设置（bit0=MIC1、bit1=MIC2、bit2=MIC3）：
  MIC1/MIC2 用 `CHERRYAI_22_AUDIO_INPUT_GAIN`（默认 30dB），MIC3（回采）用
  `CHERRYAI_22_AUDIO_REFERENCE_GAIN`（默认 0dB，回采为线路电平，30dB 会直接削波）；
* `Read()` 在驱动层把 MIC1、MIC2 平均成一路麦克风，再附上 MIC3 硬件回采，固定输出 `[麦克风, MIC3]`
  （`MR`，与官方 S3-BOX 相同）；不要把 MIC1/MIC2 作为 AFE 的两路麦克风输入（`MMR`），
  小智进入对话/录音后 AFE 输出只取第一路麦克风，MIC2 会不起作用；
* `CHERRYAI_22_AUDIO_DUAL_MIC=1`（默认）：MIC1+MIC2 双麦混合 + MIC3 硬件回采；
  `CHERRYAI_22_AUDIO_DUAL_MIC=0`：仅 MIC1 单麦 + MIC3 硬件回采；
* 录音启动静音（消除开启瞬间的“噗”声）：`EnableInput()` 后 `CHERRYAI_22_AUDIO_INPUT_WARMUP_MS`
  （默认 100ms）内 `Read()` 照常读走 I2S 数据但输出全 0，窗口结束后正常输出；
* 诊断开关 `CHERRYAI_22_AUDIO_PEAK_DEBUG`（默认 0）：改为 1 时每帧打印
  `[dbg] MIC peak: MIC1(s0)=…, MIC2(s2)=…, REF(s1)=…, s3=…`。

## 自然对话（随时打断）

* `config.json` 的 `sdkconfig_append` 写入 `CONFIG_USE_DEVICE_AEC=y`；
  `main/Kconfig.projbuild` 的 `USE_DEVICE_AEC` 依赖列表已加入 `BOARD_TYPE_CHERRYAI_22`；
* 播放参考取自 MIC3 硬件回采通道，AFE 启用 AEC 后播报中的回声被消去，用户随时开口即可打断；
* 开启后默认聆听模式为 `Realtime`：一次唤醒/单击中键后，每轮回复结束自动继续聆听；
* 若需暂时关闭 AEC/自然对话，把 `config.json` 中的 `CONFIG_USE_DEVICE_AEC=y` 去掉即可。

## 开机版本号与配网回环

* 网络启动前在屏幕顶部显示“小智 x.x.x”并停留 `CHERRYAI_22_BOOT_VERSION_MS`（默认 3000 ms），
  随后开始联网/配网；停留期间按中键可直接进入配网；
* 配网模式（`WifiConfiguring`）下中间键改为**按下录音、松开回放**（`OnPressDown` → `StartListening()`，
  `OnPressUp` → `StopListening()`），不再是单击切换。

## 屏幕诊断

`config.h` 的 `CHERRYAI_22_DISPLAY_SELFTEST` 默认为 **0（关闭）**，开机约 0.4 s 直接进入 LVGL 界面。
改为 `1` 重编后，接入 LVGL 之前会依次显示约 16 秒纯色 R/G/B/W（各 1 s）→
全屏 8 色竖条（6 s）→ 20 行分块阶梯图案（6 s），随后进入正常界面。

## 构建

```sh
python3 scripts/build.py cherryai-22 --name cherryai-22 --language zh-CN
# 产物：build/merged-binary.bin（烧录到 0x0）
```
