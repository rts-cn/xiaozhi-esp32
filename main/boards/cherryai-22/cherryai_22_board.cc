#include "cherryai_22_audio_codec.h"
#include "config.h"

#include "application.h"
#include "assets/lang_config.h"
#include "button.h"
#include "display/lcd_display.h"
#include "led/led.h"
#include "wifi_board.h"

#include <driver/gpio.h>
#include <driver/i2c_master.h>
#include <driver/ledc.h>
#include <driver/spi_common.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <wifi_manager.h>

#include <string>

#define TAG "CherryAi22Board"

// 模组内部电池分压接在 GPIO3 / ADC1_CH2
#define BATTERY_ADC_CHANNEL ADC_CHANNEL_2
#define BATTERY_ADC_ATTEN ADC_ATTEN_DB_12

// LED2 呼吸灯：LEDC PWM。背光占用 LEDC_TIMER_0 / LEDC_CHANNEL_0，这里用 TIMER_1 / CHANNEL_1
#define LED_PWM_MODE LEDC_LOW_SPEED_MODE
#define LED_PWM_TIMER LEDC_TIMER_1
#define LED_PWM_CHANNEL LEDC_CHANNEL_1
#define LED_PWM_FREQ_HZ 1000
#define LED_PWM_BITS LEDC_TIMER_10_BIT
#define LED_PWM_MAX_DUTY 1023
// 20 ms 一个 tick，100 个 tick（2 s）完成一次“渐亮 1 s + 渐暗 1 s”的呼吸周期
#define LED_BREATH_TICKS 100
#define LED_TIMER_PERIOD_US (20 * 1000)

class CherryAi22Board : public WifiBoard {
private:
    i2c_master_bus_handle_t codec_i2c_bus_ = nullptr;
    Button boot_button_;
    Button volume_up_button_;
    Button volume_down_button_;
    Display* display_ = nullptr;
    uint16_t* test_full_ = nullptr;

    adc_oneshot_unit_handle_t adc1_handle_ = nullptr;
    adc_cali_handle_t adc1_cali_handle_ = nullptr;
    bool adc_calibrated_ = false;
    esp_timer_handle_t battery_timer_ = nullptr;
    int last_battery_voltage_ = 0;
    int last_battery_percentage_ = -1;

    // 20 ms 周期：LED2 呼吸灯（渐亮/渐暗各 1 s）；每 500 个 tick（10 s）刷新一次电量
    static void BatteryTimerCallback(void* arg) {
        static uint16_t breath_tick_ = 0;
        static uint16_t battery_tick_ = 0;
        CherryAi22Board* board = static_cast<CherryAi22Board*>(arg);

        // 三角波亮度 0 -> 98 -> 0，LEDC 10bit 占空比 0..1023
        breath_tick_++;
        if (breath_tick_ >= LED_BREATH_TICKS) {
            breath_tick_ = 0;
        }
        int level = (breath_tick_ < LED_BREATH_TICKS / 2)
                        ? (int)breath_tick_ * 2
                        : (int)(LED_BREATH_TICKS - breath_tick_) * 2;
        uint32_t duty = (uint32_t)((LED_PWM_MAX_DUTY * level) / 100);
        ledc_set_duty(LED_PWM_MODE, LED_PWM_CHANNEL, duty);
        ledc_update_duty(LED_PWM_MODE, LED_PWM_CHANNEL);

        if (++battery_tick_ >= (10 * 1000 * 1000 / LED_TIMER_PERIOD_US)) {
            battery_tick_ = 0;
            board->UpdateBatteryStatus();
        }
    }

    void UpdateBatteryStatus() {
        last_battery_voltage_ = ReadBatteryVoltage();
        last_battery_percentage_ = CalculateBatteryPercentage(last_battery_voltage_);
        if (adc_calibrated_) {
            ESP_LOGD(TAG, "Battery: %d mV, %d%%", last_battery_voltage_, last_battery_percentage_);
        }
    }

    void InitializeLed() {
        // LED2：LEDC PWM 驱动做呼吸灯。低电平点亮 => 输出反相（duty 越大越亮）
        ledc_timer_config_t led_timer = {
            .speed_mode = LED_PWM_MODE,
            .duty_resolution = LED_PWM_BITS,
            .timer_num = LED_PWM_TIMER,
            .freq_hz = LED_PWM_FREQ_HZ,
            .clk_cfg = LEDC_AUTO_CLK,
            .deconfigure = false,
        };
        ESP_ERROR_CHECK(ledc_timer_config(&led_timer));

        ledc_channel_config_t led_channel = {};
        led_channel.gpio_num = BUILTIN_LED_GPIO;
        led_channel.speed_mode = LED_PWM_MODE;
        led_channel.channel = LED_PWM_CHANNEL;
        led_channel.timer_sel = LED_PWM_TIMER;
        led_channel.duty = 0;
        led_channel.hpoint = 0;
        led_channel.flags.output_invert = (BUILTIN_LED_ACTIVE_LEVEL == 0);
        ESP_ERROR_CHECK(ledc_channel_config(&led_channel));

        // 充电状态输入：CHRG / DONE 为开漏输出，开启内部上拉
        gpio_config_t chg_config = {
            .pin_bit_mask = (1ULL << CHARGING_GPIO) | (1ULL << DONE_GPIO),
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        ESP_ERROR_CHECK(gpio_config(&chg_config));
    }

    void InitializeCodecI2c() {
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags =
                {
                    .enable_internal_pullup = 1,
                },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &codec_i2c_bus_));
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_MOSI_GPIO;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_SCLK_GPIO;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(DISPLAY_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

#if CHERRYAI_22_DISPLAY_SELFTEST
    // 屏幕诊断（在创建 SpiLcdDisplay / 接入 LVGL 之前执行，不会与 LVGL 抢 SPI，也不阻塞系统启动）：
    //   A：全屏纯色 R/G/B/W（各 1s）        —— 确认背光、颜色、全屏写入
    //   B：全屏 8 色竖条 + 3px 黑边框（6s） —— 确认整屏图案显示
    //   C：20 行分块（与 LVGL 刷新方式一致），每块带右移阶梯白块（6s）
    // 若 A/B 可见而 C 异常 => 问题在分块刷新或 LVGL；若 A/B/C 都不可见 => 屏/排线/背光/SPI
    // 硬件方向。
    static void BuildBarsPattern(uint16_t* buf, int y_start, int rows, int chunk_index) {
        static const uint16_t bars[8] = {0xFFFF, 0xFFE0, 0x07FF, 0x07E0,
                                         0xF81F, 0xF800, 0x001F, 0x0000};
        for (int r = 0; r < rows; r++) {
            int y = y_start + r;
            for (int x = 0; x < DISPLAY_WIDTH; x++) {
                uint16_t color = bars[x / 30];
                if (x < 3 || x >= DISPLAY_WIDTH - 3 || y < 3 || y >= DISPLAY_HEIGHT - 3) {
                    color = 0x0000;
                }
                if (chunk_index >= 0) {
                    int mx = 6 + chunk_index * 19;
                    int my = y_start + 4;
                    if (x >= mx && x < mx + 12 && y >= my && y < my + 12) {
                        color = 0xFFFF;
                    }
                }
                buf[r * DISPLAY_WIDTH + x] = color;
            }
        }
    }

    void RunDisplayPatternTest(esp_lcd_panel_handle_t panel) {
        uint16_t* full = test_full_;
        uint16_t* strip =
            (uint16_t*)heap_caps_malloc(DISPLAY_WIDTH * 20 * sizeof(uint16_t), MALLOC_CAP_DMA);
        if (panel == nullptr || full == nullptr || strip == nullptr) {
            ESP_LOGE(TAG, "DISPTEST: alloc failed panel=%p full=%p strip=%p", panel, full, strip);
            if (strip != nullptr) {
                heap_caps_free(strip);
            }
            return;
        }
        // 背光打满（先触发 Backlight 单例，让 LEDC 接管背光 GPIO）
        GetBacklight();
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 1023);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);

        // 阶段 A：纯色全屏
        static const uint16_t colors[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
        static const char* names[4] = {"RED", "GREEN", "BLUE", "WHITE"};
        ESP_LOGW(TAG, "DISPTEST A: solid R/G/B/W x 1s");
        for (int c = 0; c < 4; c++) {
            for (size_t i = 0; i < (size_t)DISPLAY_WIDTH * DISPLAY_HEIGHT; i++) {
                full[i] = colors[c];
            }
            esp_err_t err =
                esp_lcd_panel_draw_bitmap(panel, 0, 0, DISPLAY_WIDTH, DISPLAY_HEIGHT, full);
            ESP_LOGW(TAG, "DISPTEST A: fill %s -> %s", names[c], esp_err_to_name(err));
            vTaskDelay(pdMS_TO_TICKS(1000));
        }

        // 阶段 B：全屏 8 色竖条
        BuildBarsPattern(full, 0, DISPLAY_HEIGHT, -1);
        ESP_LOGW(TAG, "DISPTEST B: FULL bars hold 6s");
        int64_t t0 = esp_timer_get_time();
        while (esp_timer_get_time() - t0 < 6000000LL) {
            esp_lcd_panel_draw_bitmap(panel, 0, 0, DISPLAY_WIDTH, DISPLAY_HEIGHT, full);
            vTaskDelay(pdMS_TO_TICKS(250));
        }

        // 阶段 C：20 行分块（与 LVGL 刷新一致）带阶梯白块
        ESP_LOGW(TAG, "DISPTEST C: CHUNK20 hold 6s");
        t0 = esp_timer_get_time();
        while (esp_timer_get_time() - t0 < 6000000LL) {
            for (int c = 0; c < DISPLAY_HEIGHT / 20; c++) {
                BuildBarsPattern(strip, c * 20, 20, c);
                esp_lcd_panel_draw_bitmap(panel, 0, c * 20, DISPLAY_WIDTH, c * 20 + 20, strip);
            }
            vTaskDelay(pdMS_TO_TICKS(250));
        }

        ESP_LOGW(TAG, "DISPTEST done, backlight 75%%");
        heap_caps_free(strip);
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 768);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
    }
#endif

    void InitializeDisplay() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_CS_GPIO;
        io_config.dc_gpio_num = DISPLAY_DC_GPIO;
        io_config.spi_mode = DISPLAY_SPI_MODE;
        io_config.pclk_hz = DISPLAY_SPI_SCLK_HZ;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(DISPLAY_SPI_HOST, &io_config, &panel_io));

        ESP_LOGD(TAG, "Install ST7789 driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_GPIO;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel));

        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));

#if CHERRYAI_22_DISPLAY_SELFTEST
        // 在创建 SpiLcdDisplay（接入 LVGL）之前做整屏/分块图案自检，约 15 秒
        RunDisplayPatternTest(panel);
#endif

        display_ = new SpiLcdDisplay(panel_io, panel, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                     DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X,
                                     DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeButtons() {
        // SW4（中间）：
        //   * 开机未配网时单击进入配网；
        //   * 配网模式下：按住录音（AudioTesting），松开停止并回放刚才的录音；
        //   * 其余时候单击 = ToggleChatState（自然对话：开始/结束对话，播报中单击可打断）
        //   设备端 AEC 开启后默认聆听模式为 Realtime，回复结束自动回到聆听，可直接接着说话。
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            auto state = app.GetDeviceState();
            if (state == kDeviceStateStarting && !WifiManager::GetInstance().IsConnected()) {
                EnterWifiConfigMode();
                return;
            }
            // 配网模式下的录音/回放改由“按下/松开”处理，这里不再做单击开关切换
            if (state == kDeviceStateWifiConfiguring || state == kDeviceStateAudioTesting) {
                return;
            }
            app.ToggleChatState();
        });
        boot_button_.OnPressDown([this]() {
            auto& app = Application::GetInstance();
            // 配网模式下按住 = 开始录音（进入 AudioTesting）
            if (app.GetDeviceState() == kDeviceStateWifiConfiguring) {
                app.StartListening();
            }
        });
        boot_button_.OnPressUp([this]() {
            auto& app = Application::GetInstance();
            auto state = app.GetDeviceState();
            // 配网模式下松开 = 停止录音并回放；WifiConfiguring 也发一次，防止极短按下时
            // 主循环还没处理 START 事件（START/STOP 事件位会按顺序处理，不会漏掉回放）
            if (state == kDeviceStateAudioTesting || state == kDeviceStateWifiConfiguring) {
                app.StopListening();
            }
        });

        volume_up_button_.OnClick([this]() {
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() + 10;
            if (volume > 100) {
                volume = 100;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });
        volume_up_button_.OnLongPress([this]() {
            GetAudioCodec()->SetOutputVolume(100);
            GetDisplay()->ShowNotification(Lang::Strings::MAX_VOLUME);
        });

        volume_down_button_.OnClick([this]() {
            auto codec = GetAudioCodec();
            auto volume = codec->output_volume() - 10;
            if (volume < 0) {
                volume = 0;
            }
            codec->SetOutputVolume(volume);
            GetDisplay()->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume));
        });
        volume_down_button_.OnLongPress([this]() {
            GetAudioCodec()->SetOutputVolume(0);
            GetDisplay()->ShowNotification(Lang::Strings::MUTED);
        });
    }

    void InitializeBatteryAdc() {
        adc_oneshot_unit_init_cfg_t init_config = {
            .unit_id = ADC_UNIT_1,
        };
        ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config, &adc1_handle_));

        adc_oneshot_chan_cfg_t config = {
            .atten = BATTERY_ADC_ATTEN,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        ESP_ERROR_CHECK(adc_oneshot_config_channel(adc1_handle_, BATTERY_ADC_CHANNEL, &config));

        adc_cali_handle_t handle = NULL;
        esp_err_t ret = ESP_FAIL;
        adc_calibrated_ = false;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        if (!adc_calibrated_) {
            ESP_LOGI(TAG, "Use curve fitting calibration");
            adc_cali_curve_fitting_config_t cali_config = {
                .unit_id = ADC_UNIT_1,
                .chan = BATTERY_ADC_CHANNEL,
                .atten = BATTERY_ADC_ATTEN,
                .bitwidth = ADC_BITWIDTH_DEFAULT,
            };
            ret = adc_cali_create_scheme_curve_fitting(&cali_config, &handle);
            if (ret == ESP_OK) {
                adc_calibrated_ = true;
            }
        }
#endif

#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
        if (!adc_calibrated_) {
            ESP_LOGI(TAG, "Use line fitting calibration");
            adc_cali_line_fitting_config_t cali_config = {
                .unit_id = ADC_UNIT_1,
                .chan = BATTERY_ADC_CHANNEL,
                .atten = BATTERY_ADC_ATTEN,
                .bitwidth = ADC_BITWIDTH_DEFAULT,
            };
            ret = adc_cali_create_scheme_line_fitting(&cali_config, &handle);
            if (ret == ESP_OK) {
                adc_calibrated_ = true;
            }
        }
#endif

        adc1_cali_handle_ = handle;
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "Battery ADC calibration ok");
        } else {
            ESP_LOGW(TAG, "Battery ADC calibration not available (eFuse not burned?), skip");
        }
    }

    void InitializeTimer() {
        esp_timer_create_args_t timer_args = {
            .callback = &BatteryTimerCallback,
            .arg = this,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "battery_timer",
            .skip_unhandled_events = false,
        };
        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &battery_timer_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(battery_timer_, LED_TIMER_PERIOD_US));
    }

    int ReadBatteryVoltage() {
        int adc_raw = 0;
        int64_t sum = 0;
        int voltage = 0;
        for (int i = 0; i < 10; i++) {
            if (adc_oneshot_read(adc1_handle_, BATTERY_ADC_CHANNEL, &adc_raw) != ESP_OK) {
                return 0;
            }
            sum += adc_raw;
        }
        adc_raw = (int)(sum / 10);
        if (adc_calibrated_) {
            if (adc_cali_raw_to_voltage(adc1_cali_handle_, adc_raw, &voltage) != ESP_OK) {
                return 0;
            }
        }
        // 模组内部 1:2 分压，换算回电池电压（*3 经验系数）
        return voltage * 3;
    }

    int CalculateBatteryPercentage(int voltage) {
        if (!adc_calibrated_ || voltage <= 0) {
            return -1;
        }
        const int min_voltage = 3000;  // 3.0V
        const int max_voltage = 4200;  // 4.2V
        if (voltage < min_voltage) {
            return 0;
        } else if (voltage > max_voltage) {
            return 100;
        }
        return (voltage - min_voltage) * 100 / (max_voltage - min_voltage);
    }

public:
    CherryAi22Board()
        : boot_button_(BOOT_BUTTON_GPIO),
          volume_up_button_(VOLUME_UP_BUTTON_GPIO),
          volume_down_button_(VOLUME_DOWN_BUTTON_GPIO) {
        ESP_LOGI(TAG, "Initializing CherryAI-22 (ESP32-S3-AI-2-BOARD v2.0)");
        InitializeLed();
        InitializeCodecI2c();
        InitializeSpi();
#if CHERRYAI_22_DISPLAY_SELFTEST
        // 诊断用整帧缓冲提前分配（运行期内部 DMA 内存不够 115KB 连续块）
        test_full_ = (uint16_t*)heap_caps_malloc(DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t),
                                                 MALLOC_CAP_DMA);
#endif
        InitializeDisplay();
        InitializeButtons();
        InitializeBatteryAdc();
        UpdateBatteryStatus();
        InitializeTimer();
        GetBacklight()->RestoreBrightness();
    }

    ~CherryAi22Board() {
        if (battery_timer_ != nullptr) {
            esp_timer_stop(battery_timer_);
            esp_timer_delete(battery_timer_);
        }
        if (adc1_handle_ != nullptr) {
            adc_oneshot_del_unit(adc1_handle_);
        }
        if (adc_calibrated_ && adc1_cali_handle_ != nullptr) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
            adc_cali_delete_scheme_curve_fitting(adc1_cali_handle_);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
            adc_cali_delete_scheme_line_fitting(adc1_cali_handle_);
#endif
        }
    }

    void OnBeforeWifiConnect() override {
#if CHERRYAI_22_BOOT_VERSION_MS > 0
        // 开机在屏幕上显示小智版本号（如“小智 2.6.0”），停留片刻再开始联网/配网。
        // 必须放在 WiFi 管理器初始化之后、首次连接尝试之前：这样在版本号停留期间
        // 按中键进入配网时 WiFi 已就绪，AP 能正常启动；停留结束后 TryWifiConnect()
        // 也会检测到已处于配网模式而跳过连接已保存的 WiFi，不会自动跳到激活码流程。
        if (display_ != nullptr) {
            std::string version_text = std::string("小智 ") + esp_app_get_description()->version;
            ESP_LOGI(TAG, "Boot version: %s", version_text.c_str());
            display_->ShowNotification(version_text.c_str(), CHERRYAI_22_BOOT_VERSION_MS + 2000);
            vTaskDelay(pdMS_TO_TICKS(CHERRYAI_22_BOOT_VERSION_MS));
        }
#endif
    }

    virtual Led* GetLed() override {
        static NoLed led;
        return &led;
    }

    virtual AudioCodec* GetAudioCodec() override {
        static CherryAi22AudioCodec audio_codec(
            codec_i2c_bus_, AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE, AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8311_ADDR, AUDIO_CODEC_ES7210_ADDR,
            CHERRYAI_22_AUDIO_DUAL_MIC ? 2 : 1, CHERRYAI_22_AUDIO_INPUT_GAIN,
            CHERRYAI_22_AUDIO_INPUT_REFERENCE != 0, CHERRYAI_22_AUDIO_REFERENCE_GAIN);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override { return display_; }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    int GetBatteryVoltage() { return last_battery_voltage_; }

    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        level = last_battery_percentage_;

        // LGS4056HDA：CHRG 低电平=充电中，DONE 低电平=充电完成；无充电输入时两者均为高
        int chg = gpio_get_level(CHARGING_GPIO);
        int done = gpio_get_level(DONE_GPIO);
        if (chg == 0 && done == 1) {
            charging = true;
            discharging = false;
        } else {
            // (0,0)、(1,0)、(1,1) 均视为未在充电
            charging = false;
            discharging = true;
        }
        return true;
    }
};

DECLARE_BOARD(CherryAi22Board);
