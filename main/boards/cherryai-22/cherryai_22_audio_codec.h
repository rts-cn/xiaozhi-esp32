#ifndef _CHERRYAI_22_AUDIO_CODEC_H
#define _CHERRYAI_22_AUDIO_CODEC_H

#include "audio_codec.h"

#include <esp_codec_dev.h>
#include <esp_codec_dev_defaults.h>
#include <mutex>
#include <vector>

// CherryAI-22 音频编解码器（ES8311 播放 + ES7210 采集 + MIC3 硬件回采）
//
// 硬件事实（模组 ESP32-S3-AI-2 原理图 v1.1）：
//   * ES7210 的 MIC1、MIC2 为差分输入，分别接模组外 MIC1P/MIC1N（CN5）、MIC2P/MIC2N（CN4）；
//   * ES8311 的 OUTP/OUTN 经 C19/C18 1uF 后，由 C37/C38 1uF 耦合到 ES7210 的
//     MIC3P/MIC3N（pin31/pin32），构成硬件播放回采通路（AEC reference）；
//   * ES7210 选中 >=3 路 MIC 时进入 TDM 模式，4 个时隙顺序为
//         slot0 = MIC1, slot1 = MIC3（硬件回采）, slot2 = MIC2, slot3 = MIC4（未接）
//     因此 MIC2 在 slot2、硬件回采在 slot1；
//   * 回采信号是 ES8311 输出线路电平、直连无衰减，ES7210 MIC3 的 PGA 必须设为 0dB。
//
// 采集方式（与官方 BoxAudioCodec 一致）：
//   * 输入按完整 4 时隙 TDM 配置（channel=4, channel_mask=0xF），硬件读出
//     [MIC1(slot0), MIC3(slot1, 回采), MIC2(slot2), MIC4(slot3, 丢弃)]；
//     注意不能只选部分时隙（如 0/1/2），ESP32-S3 TDM RX 上会与 ES7210 的 4 时隙输出
//     对不齐，导致 MIC2 不生效；
//   * 通道增益按物理 MIC 编号掩码设置（bit0=MIC1，bit1=MIC2，bit2=MIC3），
//     与 TDM 时隙顺序无关；MIC1/MIC2 用话筒增益，MIC3（回采）用 reference_gain（默认 0dB）；
//   * Read() 按固定 4 时隙顺序取数（slot0=MIC1、slot1=MIC3 回采、slot2=MIC2），丢弃 slot3，
//     把 MIC1+MIC2 平均成一路麦克风（双麦），再附上 MIC3 硬件回采，输出固定为单麦+参考 "MR"。
//     说明：不要把 MIC1/MIC2 作为 AFE 的 "MMR" 两路麦克风输入——小智唤醒后进入
//     对话/录音时会 disable_wakenet()，esp-sr AFE 输出此时只取第一路麦克风，
//     MIC2 会完全不起作用；在驱动层混成一路后两路麦在唤醒/对话/录音回放中都生效。
class CherryAi22AudioCodec : public AudioCodec {
private:
    const audio_codec_data_if_t* data_if_ = nullptr;
    const audio_codec_ctrl_if_t* out_ctrl_if_ = nullptr;
    const audio_codec_if_t* out_codec_if_ = nullptr;
    const audio_codec_ctrl_if_t* in_ctrl_if_ = nullptr;
    const audio_codec_if_t* in_codec_if_ = nullptr;
    const audio_codec_gpio_if_t* gpio_if_ = nullptr;

    esp_codec_dev_handle_t output_dev_ = nullptr;
    esp_codec_dev_handle_t input_dev_ = nullptr;
    std::mutex data_if_mutex_;

    int mic_channels_ = 2;             // 物理麦克风通道数：1=仅MIC1，2=MIC1+MIC2（混成一路送上层）
    float input_gain_db_ = 30.0f;      // MIC1/MIC2 话筒增益（dB）
    float reference_gain_db_ = 0.0f;   // MIC3 硬件回采增益（dB），回采为线路电平必须 0dB
    bool ref_input_ = true;            // 是否附送硬件回采参考通道（设备端 AEC 用）
    std::vector<int16_t> raw_buffer_;  // TDM 原始数据缓冲（按 channel_mask 选中的时隙交错）
    int64_t input_warmup_until_us_ =
        0;  // 输入使能后的启动静音截止时间（esptimer us），消除开启 pop

    void CreateDuplexChannels(gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout,
                              gpio_num_t din);

    virtual int Read(int16_t* dest, int samples) override;
    virtual int Write(const int16_t* data, int samples) override;

public:
    CherryAi22AudioCodec(void* i2c_master_handle, int input_sample_rate, int output_sample_rate,
                         gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws, gpio_num_t dout,
                         gpio_num_t din, gpio_num_t pa_pin, uint8_t es8311_addr,
                         uint8_t es7210_addr, int mic_channels = 2, float input_gain = 30.0f,
                         bool input_reference = true, float reference_gain = 0.0f);
    virtual ~CherryAi22AudioCodec();

    virtual void SetOutputVolume(int volume) override;
    virtual void EnableInput(bool enable) override;
    virtual void EnableOutput(bool enable) override;
};

#endif  // _CHERRYAI_22_AUDIO_CODEC_H
