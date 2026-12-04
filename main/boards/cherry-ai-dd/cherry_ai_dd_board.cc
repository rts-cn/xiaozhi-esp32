#include "wifi_board.h"
#include "codecs/box_audio_codec.h"
#include "display/display.h"
#include "application.h"
#include "button.h"
#include "led/single_led.h"
#include "device_state.h"
#include "config.h"

#include <esp_log.h>
#include <driver/gpio.h>
#include <driver/i2c_master.h>

#define TAG "CherryAiDd"

// CherryAI-DD：ESP32-S3-LCD-EV-BOARD v1.5 主板，未接 LCD 子板（无屏幕、无 TCA9554）
// - 音频：ES8311(喇叭) + ES7210(双麦)，I2C 47/48
// - 功放使能：GPIO4（子板上的 TCA9554 不存在，改为直驱）
// - 指示灯：WS2812 @ GPIO1
// - 按键：BOOT @ GPIO0（短按打断/继续对话，开机态短按进配网）
class CherryAiDdBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t codec_i2c_bus_ = nullptr;
    Button boot_button_;
    Display* display_ = nullptr;
    Led* led_ = nullptr;

    void InitializeCodecI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &codec_i2c_bus_));

        // 功放使能脚
        gpio_config_t pa_conf = {
            .pin_bit_mask = BIT64(AUDIO_CODEC_PA_PIN),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        gpio_config(&pa_conf);
        gpio_set_level(AUDIO_CODEC_PA_PIN, 0);
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
        boot_button_.OnPressDown([this]() {
            Application::GetInstance().StartListening();
        });
        boot_button_.OnPressUp([this]() {
            Application::GetInstance().StopListening();
        });
    }

public:
    CherryAiDdBoard() : boot_button_(BOOT_BUTTON_GPIO) {
        InitializeCodecI2c();
        InitializeButtons();
        // 设备没有接屏幕，直接使用 NoDisplay，避免显示初始化失败影响语音功能
        display_ = new NoDisplay();
        ESP_LOGI(TAG, "Headless board (no LCD sub-board), display disabled");
    }

    virtual AudioCodec* GetAudioCodec() override {
        // 厂家确认本板硬件回采：ES7210 TDM slot1(物理 MIC3) 为喇叭回采通道
        // 增益 24 dB 与原固件 CODEC_ADC_VOLUME_DB 保持一致
        static BoxAudioCodec audio_codec(
            codec_i2c_bus_,
            AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN,
            AUDIO_CODEC_ES8311_ADDR,
            AUDIO_CODEC_ES7210_ADDR,
            true,
            24.0f);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Led* GetLed() override {
        if (led_ == nullptr) {
            led_ = new SingleLed(BUILTIN_LED_GPIO);
        }
        return led_;
    }
};

DECLARE_BOARD(CherryAiDdBoard);
