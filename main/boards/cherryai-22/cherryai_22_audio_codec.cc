#include "cherryai_22_audio_codec.h"
#include "config.h"

#include <driver/i2c_master.h>
#include <driver/i2s_tdm.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <cassert>
#include <cstring>

#define TAG "CherryAi22AudioCodec"

// ES7210 TDM 时隙定义（4 时隙，16bit）
//   slot0 = MIC1（外接咪头）
//   slot1 = MIC3（ES8311 OUTP/OUTN 经 C37/C38 1uF 硬件回采）
//   slot2 = MIC2（外接咪头）
//   slot3 = MIC4（未接）
static constexpr int kTdmTotalSlots = 4;
static constexpr int kTdmSlotMic1 = 0;
static constexpr int kTdmSlotMic3Ref = 1;
static constexpr int kTdmSlotMic2 = 2;

CherryAi22AudioCodec::CherryAi22AudioCodec(void* i2c_master_handle, int input_sample_rate,
                                           int output_sample_rate, gpio_num_t mclk, gpio_num_t bclk,
                                           gpio_num_t ws, gpio_num_t dout, gpio_num_t din,
                                           gpio_num_t pa_pin, uint8_t es8311_addr,
                                           uint8_t es7210_addr, int mic_channels, float input_gain,
                                           bool input_reference, float reference_gain) {
    assert(mic_channels == 1 || mic_channels == 2);
    duplex_ = true;
    ref_input_ = input_reference;
    input_reference_ = ref_input_;
    mic_channels_ = mic_channels;
    // 重要：双麦不做成 AFE 的 "MMR" 两路麦克风输入。实测小智在唤醒后调用 disable_wakenet()
    // 进入对话/录音，此时 esp-sr AFE 的输出会退回只取第一路麦克风（trigger_channel_id=2），
    // 导致 MIC2 完全不起作用。这里在驱动层把 MIC1+MIC2 平均成一路麦克风，
    // 再拼上 MIC3 硬件回采，AFE 输入固定为 "MR"（单麦+参考），两路麦始终同时生效。
    input_channels_ = 1 + (ref_input_ ? 1 : 0);
    input_sample_rate_ = input_sample_rate;
    output_sample_rate_ = output_sample_rate;
    input_gain_db_ = input_gain;
    reference_gain_db_ = reference_gain;

    CreateDuplexChannels(mclk, bclk, ws, dout, din);

    audio_codec_i2s_cfg_t i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = rx_handle_,
        .tx_handle = tx_handle_,
    };
    data_if_ = audio_codec_new_i2s_data(&i2s_cfg);
    assert(data_if_ != NULL);

    // Output: ES8311 (DAC only)
    audio_codec_i2c_cfg_t i2c_cfg = {
        .port = (i2c_port_t)1,
        .addr = es8311_addr,
        .bus_handle = i2c_master_handle,
    };
    out_ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    assert(out_ctrl_if_ != NULL);

    gpio_if_ = audio_codec_new_gpio();
    assert(gpio_if_ != NULL);

    es8311_codec_cfg_t es8311_cfg = {};
    es8311_cfg.ctrl_if = out_ctrl_if_;
    es8311_cfg.gpio_if = gpio_if_;
    es8311_cfg.codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC;
    es8311_cfg.pa_pin = pa_pin;
    es8311_cfg.use_mclk = true;
    es8311_cfg.hw_gain.pa_voltage = 5.0f;
    es8311_cfg.hw_gain.codec_dac_voltage = 3.3f;
    out_codec_if_ = es8311_codec_new(&es8311_cfg);
    assert(out_codec_if_ != NULL);

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = out_codec_if_,
        .data_if = data_if_,
    };
    output_dev_ = esp_codec_dev_new(&dev_cfg);
    assert(output_dev_ != NULL);

    // Input: ES7210。与官方 BoxAudioCodec 一致：全部 4 路都选中让 ES7210 进入 4 时隙 TDM 模式，
    // 实际参与采样的时隙由 EnableInput() 里的 channel_mask 决定（slot0/1/2）。
    i2c_cfg.addr = es7210_addr;
    in_ctrl_if_ = audio_codec_new_i2c_ctrl(&i2c_cfg);
    assert(in_ctrl_if_ != NULL);

    es7210_codec_cfg_t es7210_cfg = {};
    es7210_cfg.ctrl_if = in_ctrl_if_;
    es7210_cfg.mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4;
    in_codec_if_ = es7210_codec_new(&es7210_cfg);
    assert(in_codec_if_ != NULL);

    dev_cfg.dev_type = ESP_CODEC_DEV_TYPE_IN;
    dev_cfg.codec_if = in_codec_if_;
    input_dev_ = esp_codec_dev_new(&dev_cfg);
    assert(input_dev_ != NULL);

    ESP_LOGI(TAG,
             "CherryAI-22 audio codec initialized, mic_channels=%d (%s), input_channels=%d (MR), "
             "ref=%d (hardware ref: MIC3=TDM slot%d @%.1fdB, mic gain=%.1fdB)",
             mic_channels_, mic_channels_ == 2 ? "MIC1+MIC2 mixed to mono" : "MIC1 only",
             input_channels_, ref_input_ ? 1 : 0, kTdmSlotMic3Ref, reference_gain, input_gain);
}

CherryAi22AudioCodec::~CherryAi22AudioCodec() {
    ESP_ERROR_CHECK(esp_codec_dev_close(output_dev_));
    esp_codec_dev_delete(output_dev_);
    ESP_ERROR_CHECK(esp_codec_dev_close(input_dev_));
    esp_codec_dev_delete(input_dev_);

    audio_codec_delete_codec_if(in_codec_if_);
    audio_codec_delete_ctrl_if(in_ctrl_if_);
    audio_codec_delete_codec_if(out_codec_if_);
    audio_codec_delete_ctrl_if(out_ctrl_if_);
    audio_codec_delete_gpio_if(gpio_if_);
    audio_codec_delete_data_if(data_if_);
}

void CherryAi22AudioCodec::CreateDuplexChannels(gpio_num_t mclk, gpio_num_t bclk, gpio_num_t ws,
                                                gpio_num_t dout, gpio_num_t din) {
    assert(input_sample_rate_ == output_sample_rate_);

    i2s_chan_config_t chan_cfg = {
        .id = I2S_NUM_0,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = AUDIO_CODEC_DMA_DESC_NUM,
        .dma_frame_num = AUDIO_CODEC_DMA_FRAME_NUM,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .intr_priority = 0,
    };
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, &tx_handle_, &rx_handle_));

    // TX: 标准立体声 I2S 给 ES8311（单声道数据）
    i2s_std_config_t std_cfg = {
        .clk_cfg =
            {
                .sample_rate_hz = (uint32_t)output_sample_rate_,
                .clk_src = I2S_CLK_SRC_DEFAULT,
                .ext_clk_freq_hz = 0,
                .mclk_multiple = I2S_MCLK_MULTIPLE_256,
            },
        .slot_cfg =
            {
                .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
                .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
                .slot_mode = I2S_SLOT_MODE_STEREO,
                .slot_mask = I2S_STD_SLOT_BOTH,
                .ws_width = I2S_DATA_BIT_WIDTH_16BIT,
                .ws_pol = false,
                .bit_shift = true,
                .left_align = true,
                .big_endian = false,
                .bit_order_lsb = false,
            },
        .gpio_cfg =
            {
                .mclk = mclk,
                .bclk = bclk,
                .ws = ws,
                .dout = dout,
                .din = I2S_GPIO_UNUSED,
                .invert_flags =
                    {
                        .mclk_inv = false,
                        .bclk_inv = false,
                        .ws_inv = false,
                    },
            },
    };

    // RX: 4 时隙 TDM 接收 ES7210；与官方 BoxAudioCodec 相同，先初始化 4 个时隙，
    // 实际启用的时隙在 EnableInput() 里由 esp_codec_dev 按 channel_mask 重新配置。
    i2s_tdm_config_t tdm_cfg = {
        .clk_cfg =
            {
                .sample_rate_hz = (uint32_t)input_sample_rate_,
                .clk_src = I2S_CLK_SRC_DEFAULT,
                .ext_clk_freq_hz = 0,
                .mclk_multiple = I2S_MCLK_MULTIPLE_256,
                .bclk_div = 8,
            },
        .slot_cfg =
            {
                .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
                .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
                .slot_mode = I2S_SLOT_MODE_STEREO,
                .slot_mask = i2s_tdm_slot_mask_t(I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 |
                                                 I2S_TDM_SLOT3),
                .ws_width = I2S_TDM_AUTO_WS_WIDTH,
                .ws_pol = false,
                .bit_shift = true,
                .left_align = false,
                .big_endian = false,
                .bit_order_lsb = false,
                .skip_mask = false,
                .total_slot = I2S_TDM_AUTO_SLOT_NUM,
            },
        .gpio_cfg =
            {
                .mclk = mclk,
                .bclk = bclk,
                .ws = ws,
                .dout = I2S_GPIO_UNUSED,
                .din = din,
                .invert_flags =
                    {
                        .mclk_inv = false,
                        .bclk_inv = false,
                        .ws_inv = false,
                    },
            },
    };

    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx_handle_, &std_cfg));
    ESP_ERROR_CHECK(i2s_channel_init_tdm_mode(rx_handle_, &tdm_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(tx_handle_));
    ESP_ERROR_CHECK(i2s_channel_enable(rx_handle_));
    ESP_LOGI(TAG, "Duplex channels created (TX std, RX TDM %d slots)", kTdmTotalSlots);
}

void CherryAi22AudioCodec::SetOutputVolume(int volume) {
    ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(output_dev_, volume));
    AudioCodec::SetOutputVolume(volume);
}

void CherryAi22AudioCodec::EnableInput(bool enable) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    if (enable == input_enabled_) {
        return;
    }
    if (enable) {
        // 必须请求完整 4 时隙 TDM（channel=4, channel_mask=0xF）：
        // 部分掩码（如只选 slot0/1/2）在 ESP32-S3 TDM RX 上会与 ES7210 的 4 时隙输出
        // 对不齐，导致取到的“MIC2”并不是真正的 slot2（回放/对话里只剩 MIC1 生效）。
        // Read() 里再按 slot0=MIC1、slot1=MIC3(回采)、slot2=MIC2 取数，slot3 丢弃。
        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = 16,
            .channel = kTdmTotalSlots,
            .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0) |
                            ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1) |
                            ESP_CODEC_DEV_MAKE_CHANNEL_MASK(2) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(3),
            .sample_rate = (uint32_t)input_sample_rate_,
            .mclk_multiple = 0,
        };
        ESP_ERROR_CHECK(esp_codec_dev_open(input_dev_, &fs));

        // ES7210 的增益掩码按物理 MIC 编号（bit0=MIC1，bit1=MIC2，bit2=MIC3），
        // 与 TDM 时隙顺序无关：MIC1/MIC2 用话筒增益，MIC3（硬件回采）用 0dB 参考增益，
        // 否则线路电平的回采信号会在 30dB 下直接削波。
        ESP_ERROR_CHECK(esp_codec_dev_set_in_channel_gain(
            input_dev_, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), input_gain_db_));
        if (mic_channels_ == 2) {
            ESP_ERROR_CHECK(esp_codec_dev_set_in_channel_gain(
                input_dev_, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1), input_gain_db_));
        }
        if (ref_input_) {
            ESP_ERROR_CHECK(esp_codec_dev_set_in_channel_gain(
                input_dev_, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(2), reference_gain_db_));
        }
        // ES7210 刚使能时 ADC/I2S 尚未稳定，前若干百毫秒会读到全通道满幅的冲击（pop），
        // 这里记录启动静音截止时间，Read() 在该窗口内输出静音，避免“噗”声进回放/对话。
        input_warmup_until_us_ =
            esp_timer_get_time() + (int64_t)CHERRYAI_22_AUDIO_INPUT_WARMUP_MS * 1000;
        ESP_LOGI(TAG, "Input enabled, warmup mute for %d ms", CHERRYAI_22_AUDIO_INPUT_WARMUP_MS);
    } else {
        input_warmup_until_us_ = 0;
        ESP_ERROR_CHECK(esp_codec_dev_close(input_dev_));
    }
    AudioCodec::EnableInput(enable);
}

void CherryAi22AudioCodec::EnableOutput(bool enable) {
    std::lock_guard<std::mutex> lock(data_if_mutex_);
    if (enable == output_enabled_) {
        return;
    }
    if (enable) {
        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = 16,
            .channel = 1,
            .channel_mask = 0,
            .sample_rate = (uint32_t)output_sample_rate_,
            .mclk_multiple = 0,
        };
        ESP_ERROR_CHECK(esp_codec_dev_open(output_dev_, &fs));
        ESP_ERROR_CHECK(esp_codec_dev_set_out_vol(output_dev_, output_volume_));
    } else {
        ESP_ERROR_CHECK(esp_codec_dev_close(output_dev_));
    }
    AudioCodec::EnableOutput(enable);
}

int CherryAi22AudioCodec::Read(int16_t* dest, int samples) {
    if (!input_enabled_ || samples <= 0) {
        return samples;
    }
    const int out_channels = input_channels_;
    // samples 是按“输出通道数（单路麦克风+可选参考）”计的 int16 个数
    const int frames = samples / out_channels;
    if (frames <= 0) {
        return samples;
    }

    // 硬件读出顺序（4 时隙全选，固定 4 通道）：slot0=MIC1, slot1=MIC3(参考), slot2=MIC2, slot3=MIC4
    const int raw_channels = kTdmTotalSlots;
    const int need = frames * raw_channels;
    if ((int)raw_buffer_.size() < need) {
        raw_buffer_.resize(need);
    }
    int ret = esp_codec_dev_read(input_dev_, (void*)raw_buffer_.data(), need * sizeof(int16_t));
    if (ret != ESP_CODEC_DEV_OK) {
        memset(dest, 0, samples * sizeof(int16_t));
        return samples;
    }

    const int idx_mic1 = kTdmSlotMic1;
    const int idx_ref = kTdmSlotMic3Ref;
    const int idx_mic2 = kTdmSlotMic2;

    const bool warming_up = esp_timer_get_time() < input_warmup_until_us_;
#if CHERRYAI_22_AUDIO_PEAK_DEBUG
    // 诊断：逐帧打印 4 个 TDM 时隙的峰值，用于确认 MIC1/MIC2/回采各自落在哪个时隙
    {
        int32_t peak1 = 0;
        int32_t peak2 = 0;
        int32_t peak_ref = 0;
        int32_t peak4 = 0;
        for (int i = 0; i < frames; i++) {
            int32_t mic1 = raw_buffer_[i * raw_channels + idx_mic1];
            int32_t mic2 = raw_buffer_[i * raw_channels + idx_mic2];
            int32_t ref = raw_buffer_[i * raw_channels + idx_ref];
            int32_t s3 = raw_buffer_[i * raw_channels + 3];
            if (mic1 < 0)
                mic1 = -mic1;
            if (mic2 < 0)
                mic2 = -mic2;
            if (ref < 0)
                ref = -ref;
            if (s3 < 0)
                s3 = -s3;
            if (mic1 > peak1)
                peak1 = mic1;
            if (mic2 > peak2)
                peak2 = mic2;
            if (ref > peak_ref)
                peak_ref = ref;
            if (s3 > peak4)
                peak4 = s3;
        }
        ESP_LOGI(TAG, "[dbg] MIC peak%s: MIC1(s0)=%d, MIC2(s2)=%d, REF(s1)=%d, s3=%d",
                 warming_up ? " (warmup -> output muted)" : "", (int)peak1, (int)peak2,
                 (int)peak_ref, (int)peak4);
    }
#endif

    // 启动静音窗口：ES7210 使能后的前几百毫秒输出全 0（I2S 数据已读走，DMA 正常排空），
    // 消掉开启瞬间的全通道满幅 pop，避免进入录音回放/对话/服务器。
    if (warming_up) {
        memset(dest, 0, samples * sizeof(int16_t));
        return samples;
    }

    // 重排成 AFE 期望的顺序：[单路麦克风, 可选参考]
    //   双麦时麦克风 = (MIC1 + MIC2) / 2，保证两路麦在唤醒、对话、录音回放中都生效
    for (int i = 0; i < frames; i++) {
        int16_t* out = dest + i * out_channels;
        int32_t mic1 = raw_buffer_[i * raw_channels + idx_mic1];
        int32_t mic2 = raw_buffer_[i * raw_channels + idx_mic2];
        int32_t ref = raw_buffer_[i * raw_channels + idx_ref];
        int16_t mic = (mic_channels_ == 2) ? (int16_t)((mic1 + mic2) / 2) : (int16_t)mic1;
        out[0] = mic;
        if (ref_input_) {
            out[1] = (int16_t)ref;
        }
    }
    return frames * out_channels;
}

int CherryAi22AudioCodec::Write(const int16_t* data, int samples) {
    if (output_enabled_) {
        ESP_ERROR_CHECK_WITHOUT_ABORT(
            esp_codec_dev_write(output_dev_, (void*)data, samples * sizeof(int16_t)));
    }
    return samples;
}
