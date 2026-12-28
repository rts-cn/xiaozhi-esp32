#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>
#include <esp_codec_dev_defaults.h>

// ============================================================================
// CherryAI-22 (ESP32-S3-AI-2-BOARD v2.0)
// 模组：ESP32-S3-AI-2（ESP32-S3R8 + ES8311 + ES7210 + LPA2103A + LGS4056HDA）
// ============================================================================

// ---------------------------- 音频（模组内部互连） ----------------------------
#define AUDIO_INPUT_SAMPLE_RATE 16000
#define AUDIO_OUTPUT_SAMPLE_RATE 16000

#define AUDIO_I2S_GPIO_MCLK GPIO_NUM_40
#define AUDIO_I2S_GPIO_WS GPIO_NUM_45
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_39
#define AUDIO_I2S_GPIO_DIN GPIO_NUM_21
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_48

#define AUDIO_CODEC_PA_PIN GPIO_NUM_46
#define AUDIO_CODEC_I2C_SDA_PIN GPIO_NUM_38
#define AUDIO_CODEC_I2C_SCL_PIN GPIO_NUM_47
#define AUDIO_CODEC_ES8311_ADDR ES8311_CODEC_DEFAULT_ADDR
#define AUDIO_CODEC_ES7210_ADDR ES7210_CODEC_DEFAULT_ADDR

// 麦克风与硬件回采（模组 v1.1 原理图）：
//   ES7210 TDM 4 时隙：slot0=MIC1，slot1=MIC3(ES8311 OUTP/OUTN 经 C37/C38 1uF 回采)，
//   slot2=MIC2，slot3=MIC4(未接)；MIC1/MIC2 外接咪头，MIC3 作设备端 AEC 的硬件参考。
//   1 = 双麦（MIC1+MIC2 在驱动层平均成一路麦克风，AFE 输入格式 "MR"）
//   0 = 单麦（仅 MIC1，AFE 输入格式 "MR"，与官方 BoxAudioCodec 一致）
//   注意：不要改成把 MIC1/MIC2 作为 AFE 的两路麦克风（"MMR"），小智对话/录音时
//   AFE 输出只取第一路麦克风，MIC2 会不起作用。
#define CHERRYAI_22_AUDIO_DUAL_MIC 1
// 麦克风通道增益（dB），MIC1、MIC2 同时生效
#define CHERRYAI_22_AUDIO_INPUT_GAIN 30.0f
// MIC3 硬件回采通道增益（dB）：回采取自 ES8311 OUTP/OUTN 线路电平且直连无衰减，
// 必须 0dB（ES7210 0dB 差分满幅约 2Vrms；若沿用 30dB 会直接削波）
#define CHERRYAI_22_AUDIO_REFERENCE_GAIN 0.0f
// 设备端 AEC 播放参考：1 = 使用 MIC3 硬件回采（自然对话/随时打断必需）
#define CHERRYAI_22_AUDIO_INPUT_REFERENCE 1
// 输入启动静音（毫秒）：ES7210 使能瞬间 ADC/I2S 尚未稳定，开启后的第一帧（约 60ms）会读出
// 全通道满幅冲击（pop），按住说话松开回放会听到“噗”声。驱动层在输入使能后这段时间内
// 把输出置零（仍正常读 I2S 便于 DMA 排空），之后输出正常录音。实测 pop 仅出现在开启后
// 第一帧，100 ms 可覆盖前两帧且不吞语音。
#define CHERRYAI_22_AUDIO_INPUT_WARMUP_MS 100
// 诊断开关：1 = 打印每帧 MIC1/MIC2/REF 峰值（仅排查用，正式版保持 0）
#define CHERRYAI_22_AUDIO_PEAK_DEBUG 0

// ---------------------------- 按键（低电平有效，另一端接 GND） ----------------------------
#define BOOT_BUTTON_GPIO \
    GPIO_NUM_5  // SW4（中间）：配网 / 对话 / 打断；配网模式下按住录音、松开回放
#define VOLUME_UP_BUTTON_GPIO GPIO_NUM_4    // SW3（左）：音量加
#define VOLUME_DOWN_BUTTON_GPIO GPIO_NUM_1  // SW2（右）：音量减
// SW6 -> GPIO0 为 BOOT 下载脚，SW5 -> EN 为硬件复位，软件不占用

// ---------------------------- 指示灯 / 充电检测 / 电池 ----------------------------
#define BUILTIN_LED_GPIO GPIO_NUM_2  // LED2（蓝）阴极接 IO2，低电平点亮
#define BUILTIN_LED_ACTIVE_LEVEL 0
#define CHARGING_GPIO GPIO_NUM_41   // LGS4056HDA CHRG，低电平=充电中
#define DONE_GPIO GPIO_NUM_42       // LGS4056HDA DONE，低电平=充满
#define BATTERY_ADC_PIN GPIO_NUM_3  // 模组内部电池分压 -> GPIO3 / ADC1_CH2

// ---------------------------- 显示屏 ST7789 240x240（SPI） ----------------------------
#define DISPLAY_WIDTH 240
#define DISPLAY_HEIGHT 240
#define DISPLAY_SWAP_XY false
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y false
#define DISPLAY_OFFSET_X 0
#define DISPLAY_OFFSET_Y 0

#define DISPLAY_SPI_HOST SPI3_HOST
#define DISPLAY_DC_GPIO GPIO_NUM_10             // IO10_DC  FPC1-7
#define DISPLAY_CS_GPIO GPIO_NUM_11             // IO11_CS  FPC1-8
#define DISPLAY_SCLK_GPIO GPIO_NUM_12           // IO12_SCL FPC1-9
#define DISPLAY_MOSI_GPIO GPIO_NUM_13           // IO13_SDA FPC1-10
#define DISPLAY_RST_GPIO GPIO_NUM_14            // IO14_RES FPC1-11
#define DISPLAY_SPI_MODE 0                      // ST7789 支持 mode0/3，先用最稳的 mode0
#define DISPLAY_SPI_SCLK_HZ (20 * 1000 * 1000)  // 先用 20MHz 验证，通了再考虑提速

// 背光：IO8_BLK -> R4(1k) -> Q1(MMST5551) 低边开关拉低 FPC1-2(LEDK)，高电平点亮
#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_8
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false
// 屏幕开机自检（A 纯色 / B 整屏竖条 / C 分块竖条，共约 16 秒）
//   0 = 关闭（正常启动）；1 = 开启（仅用于排查屏幕/排线故障）
#define CHERRYAI_22_DISPLAY_SELFTEST 0
// 开机时在屏幕顶部显示“小智 x.x.x”版本号并停留的时长（毫秒）；0 = 关闭
#define CHERRYAI_22_BOOT_VERSION_MS 3000

#endif  // _BOARD_CONFIG_H_
