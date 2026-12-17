#include "dual_network_board.h"
#include "codecs/no_audio_codec.h"
#include "display/lcd_display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "i2c_device.h"
#include "power_save_timer.h"
#include "assets/lang_config.h"

#include <esp_log.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_touch_ft5x06.h>
#include <esp_lvgl_port.h>
#include <lvgl.h>
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <driver/sdmmc_host.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include <esp_adc/adc_oneshot.h>
#include <esp_adc/adc_cali.h>
#include <esp_adc/adc_cali_scheme.h>
#include <esp_timer.h>
#include <esp_sleep.h>

#define TAG "CherryY2"

static constexpr const char* kSdMountPoint = "/sdcard";

class Pca9557 : public I2cDevice {
public:
    Pca9557(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {
        WriteReg(PCA9557_REG_POLARITY, 0x00);
        WriteReg(PCA9557_REG_CONFIG, PCA9557_DIRECTION_CFG);
        WriteReg(PCA9557_REG_OUTPUT, 0x00);
    }

    void SetOutputState(uint8_t bit, uint8_t level) {
        uint8_t data = ReadReg(PCA9557_REG_OUTPUT);
        if (level) {
            data |= (1u << bit);
        } else {
            data &= ~(1u << bit);
        }
        WriteReg(PCA9557_REG_OUTPUT, data);
    }

    uint8_t ReadInputs() {
        uint8_t reg = PCA9557_REG_INPUT;
        uint8_t value = 0xFF;
        if (i2c_master_transmit_receive(i2c_device_, &reg, 1, &value, 1, 100) != ESP_OK) {
            return 0xFF;
        }
        return value;
    }
};

// The stock chat UI registers no touch handler of its own. Register the
// centered emoji as the only touch target so tapping the face toggles the
// conversation state while the rest of the screen stays inert.
class CherryY2Display : public SpiLcdDisplay {
public:
    using SpiLcdDisplay::SpiLcdDisplay;

    void SetupUI() override {
        SpiLcdDisplay::SetupUI();
        DisplayLockGuard lock(this);

        if (emoji_box_ == nullptr) {
            return;
        }

        lv_obj_remove_flag(emoji_label_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(emoji_image_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(emoji_box_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(emoji_box_, 24);
        lv_obj_add_event_cb(
            emoji_box_,
            [](lv_event_t* e) {
                if (lv_event_get_code(e) != LV_EVENT_CLICKED) {
                    return;
                }
                auto& app = Application::GetInstance();
                auto state = app.GetDeviceState();
                if (state == kDeviceStateStarting || state == kDeviceStateActivating) {
                    auto& board = static_cast<DualNetworkBoard&>(Board::GetInstance());
                    if (board.GetNetworkType() == NetworkType::WIFI) {
                        ESP_LOGI(TAG, "Emoji tap: entering WiFi config mode");
                        auto& wifi_board = static_cast<WifiBoard&>(board.GetCurrentBoard());
                        wifi_board.EnterWifiConfigMode();
                    }
                    return;
                }
                if (state == kDeviceStateIdle || state == kDeviceStateSpeaking ||
                    state == kDeviceStateListening) {
                    ESP_LOGI(TAG, "Emoji tap: toggling chat state");
                    app.ToggleChatState();
                }
            },
            LV_EVENT_CLICKED, nullptr);
    }
};

class CherryY2Board : public DualNetworkBoard {
private:
    i2c_master_bus_handle_t i2c_bus_ = nullptr;
    Pca9557* pca9557_ = nullptr;
    LcdDisplay* display_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    Button boot_button_;
    Button power_button_;
    PowerSaveTimer* power_save_timer_ = nullptr;

    adc_oneshot_unit_handle_t battery_adc_ = nullptr;
    adc_cali_handle_t battery_adc_cali_ = nullptr;
    bool battery_adc_calibrated_ = false;

    esp_timer_handle_t pca_poll_timer_ = nullptr;
    esp_timer_handle_t battery_timer_ = nullptr;

    uint8_t pca_inputs_ = 0xFF;
    bool headphone_inserted_ = false;
    int headphone_poll_ticks_ = 0;
    bool charging_ = false;
    int battery_voltage_ = 0;
    int battery_level_ = 0;
    bool screen_off_ = false;
    bool display_sleeping_ = false;

    static void PcaPollTimerCallback(void* arg) {
        static_cast<CherryY2Board*>(arg)->PollPca();
    }

    static void BatteryTimerCallback(void* arg) {
        static_cast<CherryY2Board*>(arg)->UpdateBatteryStatus();
    }


    void InitializePowerLatch() {
        gpio_hold_dis(POWER_EN_PIN);
        gpio_config_t config = {};
        config.pin_bit_mask = 1ULL << POWER_EN_PIN;
        config.mode = GPIO_MODE_OUTPUT;
        config.pull_up_en = GPIO_PULLUP_DISABLE;
        config.pull_down_en = GPIO_PULLDOWN_DISABLE;
        config.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&config));
        gpio_set_level(POWER_EN_PIN, 1);
        gpio_hold_en(POWER_EN_PIN);
    }

    void InitializeI2c() {
        i2c_master_bus_config_t i2c_cfg = {};
        i2c_cfg.i2c_port = I2C_NUM_0;
        i2c_cfg.sda_io_num = TOUCH_I2C_SDA_PIN;
        i2c_cfg.scl_io_num = TOUCH_I2C_SCL_PIN;
        i2c_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
        i2c_cfg.glitch_ignore_cnt = 7;
        i2c_cfg.flags.enable_internal_pullup = 1;
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_cfg, &i2c_bus_));
    }

    void InitializePca9557() {
        pca9557_ = new Pca9557(i2c_bus_, PCA9557_I2C_ADDR);
        // Power the ML307 module only when the active network type is 4G.
        pca9557_->SetOutputState(PCA9557_PIN_ML307_EN,
                                 GetNetworkType() == NetworkType::ML307 ? 1 : 0);
        pca_inputs_ = pca9557_->ReadInputs();
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
        buscfg.miso_io_num = GPIO_NUM_NC;
        buscfg.sclk_io_num = DISPLAY_SPI_SCLK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeSharedReset() {
        gpio_config_t config = {};
        config.pin_bit_mask = 1ULL << BOARD_SHARE_RST_PIN;
        config.mode = GPIO_MODE_OUTPUT;
        config.pull_up_en = GPIO_PULLUP_DISABLE;
        config.pull_down_en = GPIO_PULLDOWN_DISABLE;
        config.intr_type = GPIO_INTR_DISABLE;
        ESP_ERROR_CHECK(gpio_config(&config));
        gpio_set_level(BOARD_SHARE_RST_PIN, 0);
        vTaskDelay(pdMS_TO_TICKS(20));
        gpio_set_level(BOARD_SHARE_RST_PIN, 1);
        vTaskDelay(pdMS_TO_TICKS(100));
    }

    void InitializeSt7789Display() {
        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = 3;
        io_config.pclk_hz = 80 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        io_config.flags.psram_dma_direct = 1;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &panel_io));

        ESP_LOGD(TAG, "Install LCD driver");
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = GPIO_NUM_NC;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(panel_io, &panel_config, &panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel_));
        ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel_, DISPLAY_SWAP_XY));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_, true));

        display_ = new CherryY2Display(panel_io, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT,
                                       DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
                                       DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeTouch() {
        esp_lcd_touch_handle_t touch = nullptr;
        esp_lcd_touch_config_t touch_cfg = {};
        touch_cfg.x_max = DISPLAY_WIDTH;
        touch_cfg.y_max = DISPLAY_HEIGHT;
        touch_cfg.rst_gpio_num = TOUCH_RST_PIN;
        // Poll touch data via LVGL instead of relying on the GPIO13 interrupt
        // event mode, so touch works even if the INT line does not toggle.
        touch_cfg.int_gpio_num = GPIO_NUM_NC;
        touch_cfg.levels.reset = 0;
        touch_cfg.levels.interrupt = 0;
        touch_cfg.flags.swap_xy = TOUCH_SWAP_XY;
        touch_cfg.flags.mirror_x = TOUCH_MIRROR_X;
        touch_cfg.flags.mirror_y = TOUCH_MIRROR_Y;

        esp_lcd_panel_io_handle_t touch_io = nullptr;
        esp_lcd_panel_io_i2c_config_t touch_io_cfg = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
        touch_io_cfg.scl_speed_hz = 400 * 1000;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus_, &touch_io_cfg, &touch_io));
        ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_ft5x06(touch_io, &touch_cfg, &touch));

        const lvgl_port_touch_cfg_t lv_touch_cfg = {
            .disp = lv_display_get_default(),
            .handle = touch,
        };
        lvgl_port_add_touch(&lv_touch_cfg);
    }

    void AdjustVolume(int delta) {
        Application::GetInstance().Schedule([this, delta]() {
            auto codec = GetAudioCodec();
            if (codec == nullptr) {
                return;
            }
            int volume = codec->output_volume() + delta;
            if (volume > 100) {
                volume = 100;
            } else if (volume < 0) {
                volume = 0;
            }
            codec->SetOutputVolume(volume);
            if (display_ != nullptr) {
                display_->ShowNotification(Lang::Strings::VOLUME + std::to_string(volume / 10));
            }
        });
    }

    void PollPca() {
        if (pca9557_ == nullptr) {
            return;
        }
        uint8_t inputs = pca9557_->ReadInputs();
        uint8_t previous = pca_inputs_;
        pca_inputs_ = inputs;

        bool vol_up = ((inputs >> PCA9557_PIN_VOL_UP) & 1u) == 0;
        bool vol_down = ((inputs >> PCA9557_PIN_VOL_DOWN) & 1u) == 0;
        bool talk = ((inputs >> PCA9557_PIN_TALK) & 1u) == 0;
        bool prev_vol_up = ((previous >> PCA9557_PIN_VOL_UP) & 1u) == 0;
        bool prev_vol_down = ((previous >> PCA9557_PIN_VOL_DOWN) & 1u) == 0;
        bool prev_talk = ((previous >> PCA9557_PIN_TALK) & 1u) == 0;

        if (vol_up && !prev_vol_up) {
            if (power_save_timer_ != nullptr) {
                power_save_timer_->WakeUp();
            }
            AdjustVolume(10);
        }
        if (vol_down && !prev_vol_down) {
            if (power_save_timer_ != nullptr) {
                power_save_timer_->WakeUp();
            }
            AdjustVolume(-10);
        }
        if (talk && !prev_talk) {
            if (power_save_timer_ != nullptr) {
                power_save_timer_->WakeUp();
            }
            Application::GetInstance().StartListening();
        } else if (!talk && prev_talk) {
            Application::GetInstance().StopListening();
        }

        // Headphone detection is polled every 200ms (30ms PCA snapshot).
        if (++headphone_poll_ticks_ >= 7) {
            headphone_poll_ticks_ = 0;
            CheckHeadphoneState();
        }
    }

    void CheckHeadphoneState() {
        bool inserted = ((pca_inputs_ >> PCA9557_PIN_HEADPHONE) & 1u) == 0;
        if (inserted != headphone_inserted_) {
            headphone_inserted_ = inserted;
            ESP_LOGI(TAG, "Headphone %s", inserted ? "inserted" : "removed");
        }
    }

    void InitializeBatteryAdc() {
        adc_oneshot_unit_init_cfg_t unit_cfg = {};
        unit_cfg.unit_id = BATTERY_ADC_UNIT;
        unit_cfg.ulp_mode = ADC_ULP_MODE_DISABLE;
        ESP_ERROR_CHECK(adc_oneshot_new_unit(&unit_cfg, &battery_adc_));

        adc_oneshot_chan_cfg_t chan_cfg = {};
        chan_cfg.atten = BATTERY_ADC_ATTEN;
        chan_cfg.bitwidth = ADC_BITWIDTH_12;
        ESP_ERROR_CHECK(adc_oneshot_config_channel(battery_adc_, BATTERY_ADC_CHANNEL, &chan_cfg));

        battery_adc_calibrated_ = false;
        esp_err_t ret = ESP_FAIL;
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        if (!battery_adc_calibrated_) {
            adc_cali_curve_fitting_config_t cali_config = {};
            cali_config.unit_id = BATTERY_ADC_UNIT;
            cali_config.chan = BATTERY_ADC_CHANNEL;
            cali_config.atten = BATTERY_ADC_ATTEN;
            cali_config.bitwidth = ADC_BITWIDTH_12;
            ret = adc_cali_create_scheme_curve_fitting(&cali_config, &battery_adc_cali_);
            if (ret == ESP_OK) {
                battery_adc_calibrated_ = true;
            }
        }
#endif
#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
        if (!battery_adc_calibrated_) {
            adc_cali_line_fitting_config_t cali_config = {};
            cali_config.unit_id = BATTERY_ADC_UNIT;
            cali_config.chan = BATTERY_ADC_CHANNEL;
            cali_config.atten = BATTERY_ADC_ATTEN;
            cali_config.bitwidth = ADC_BITWIDTH_12;
            ret = adc_cali_create_scheme_line_fitting(&cali_config, &battery_adc_cali_);
            if (ret == ESP_OK) {
                battery_adc_calibrated_ = true;
            }
        }
#endif
        if (!battery_adc_calibrated_) {
            battery_adc_cali_ = nullptr;
            ESP_LOGW(TAG, "Battery ADC calibration unavailable: %s", esp_err_to_name(ret));
        }
    }

    int ReadBatteryVoltage() {
        if (battery_adc_ == nullptr) {
            return 0;
        }
        int raw_sum = 0;
        int valid_samples = 0;
        for (int i = 0; i < 8; ++i) {
            int raw = 0;
            if (adc_oneshot_read(battery_adc_, BATTERY_ADC_CHANNEL, &raw) == ESP_OK) {
                raw_sum += raw;
                ++valid_samples;
            }
        }
        if (valid_samples == 0) {
            return 0;
        }
        int raw = raw_sum / valid_samples;
        int adc_mv = 0;
        if (battery_adc_calibrated_) {
            if (adc_cali_raw_to_voltage(battery_adc_cali_, raw, &adc_mv) != ESP_OK) {
                adc_mv = raw * 3300 / 4095;
            }
        } else {
            adc_mv = raw * 3300 / 4095;
        }
        return adc_mv * 2 + 7;
    }

    static int CalculateBatteryPercentage(int battery_mv) {
        static const struct {
            int mv;
            int percent;
        } points[] = {
            {3400, 0},   {3500, 5},   {3600, 20},  {3700, 35},  {3800, 55},
            {3900, 72},  {4000, 87},  {4100, 96},  {4160, 100},
        };
        constexpr int kPointCount = sizeof(points) / sizeof(points[0]);
        if (battery_mv <= points[0].mv) {
            return 0;
        }
        if (battery_mv >= points[kPointCount - 1].mv) {
            return 100;
        }
        for (int i = 1; i < kPointCount; ++i) {
            if (battery_mv <= points[i].mv) {
                int mv_span = points[i].mv - points[i - 1].mv;
                int percent_span = points[i].percent - points[i - 1].percent;
                int offset = battery_mv - points[i - 1].mv;
                return points[i - 1].percent + offset * percent_span / mv_span;
            }
        }
        return 100;
    }

    void UpdateBatteryStatus() {
        battery_voltage_ = ReadBatteryVoltage();
        battery_level_ = CalculateBatteryPercentage(battery_voltage_);
        charging_ = ((pca_inputs_ >> PCA9557_PIN_CHARGING) & 1u) == 0;
    }

    void InitializeTimers() {
        esp_timer_create_args_t pca_timer_args = {};
        pca_timer_args.callback = &PcaPollTimerCallback;
        pca_timer_args.arg = this;
        pca_timer_args.dispatch_method = ESP_TIMER_TASK;
        pca_timer_args.name = "cherry_y2_pca";
        pca_timer_args.skip_unhandled_events = true;
        ESP_ERROR_CHECK(esp_timer_create(&pca_timer_args, &pca_poll_timer_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(pca_poll_timer_, 30 * 1000));

        esp_timer_create_args_t battery_timer_args = {};
        battery_timer_args.callback = &BatteryTimerCallback;
        battery_timer_args.arg = this;
        battery_timer_args.dispatch_method = ESP_TIMER_TASK;
        battery_timer_args.name = "cherry_y2_batt";
        battery_timer_args.skip_unhandled_events = true;
        ESP_ERROR_CHECK(esp_timer_create(&battery_timer_args, &battery_timer_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(battery_timer_, 5 * 1000 * 1000));
    }

    void InitializeSdCard() {
        if (pca9557_ == nullptr) {
            return;
        }
        if (((pca_inputs_ >> PCA9557_PIN_SD_DETECT) & 1u) != 0) {
            ESP_LOGI(TAG, "No TF card inserted");
            return;
        }
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        host.slot = SDMMC_HOST_SLOT_0;
        sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
        slot.clk = SD_CLK_PIN;
        slot.cmd = SD_CMD_PIN;
        slot.d0 = SD_D0_PIN;
        slot.d1 = SD_D1_PIN;
        slot.d2 = SD_D2_PIN;
        slot.d3 = SD_D3_PIN;
        slot.width = 4;
        slot.cd = SDMMC_SLOT_NO_CD;
        slot.wp = SDMMC_SLOT_NO_WP;
        slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

        esp_vfs_fat_sdmmc_mount_config_t mount_config = {};
        mount_config.format_if_mount_failed = false;
        mount_config.max_files = 5;
        mount_config.allocation_unit_size = 16 * 1024;
        sdmmc_card_t* card = nullptr;
        esp_err_t ret = esp_vfs_fat_sdmmc_mount(kSdMountPoint, &host, &slot, &mount_config, &card);
        if (ret == ESP_OK) {
            ESP_LOGI(TAG, "TF card mounted at %s", kSdMountPoint);
            sdmmc_card_print_info(stdout, card);
        } else {
            ESP_LOGW(TAG, "TF card mount failed: %s", esp_err_to_name(ret));
        }
    }

    void InitializePowerSaveTimer() {
        power_save_timer_ = new PowerSaveTimer(-1, 60, 300);
        power_save_timer_->OnEnterSleepMode([this]() {
            display_sleeping_ = true;
            if (screen_off_) {
                return;
            }
            if (display_ != nullptr) {
                display_->SetPowerSaveMode(true);
            }
            GetBacklight()->SetBrightness(1);
        });
        power_save_timer_->OnExitSleepMode([this]() {
            display_sleeping_ = false;
            if (screen_off_) {
                return;
            }
            if (display_ != nullptr) {
                display_->SetPowerSaveMode(false);
            }
            GetBacklight()->RestoreBrightness();
        });
        power_save_timer_->OnShutdownRequest([this]() {
            Shutdown();
        });
        power_save_timer_->SetEnabled(true);
    }

    void Shutdown() {
        ESP_LOGI(TAG, "Powering off");
        if (panel_ != nullptr) {
            esp_lcd_panel_disp_on_off(panel_, false);
        }
        GetBacklight()->SetBrightness(0);

        // Release the pad hold taken in InitializePowerLatch() before pulling
        // POWER_EN low. Holding POWER_EN low across deep sleep/reset prevents
        // the board from powering on again, and the power key needs to be a
        // wake source so it can bring the device back from deep sleep.
        gpio_hold_dis(POWER_EN_PIN);
        gpio_set_level(POWER_EN_PIN, 0);

        // A long press triggers shutdown while the power key is still held low.
        // Wait for release before arming the low-level wake source, otherwise
        // deep sleep exits immediately and the board reboots instead of
        // powering off.
        int64_t release_wait_start = esp_timer_get_time();
        while (gpio_get_level(POWER_BUTTON_GPIO) == 0 &&
               (esp_timer_get_time() - release_wait_start) < 10 * 1000000LL) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }

        esp_sleep_enable_ext0_wakeup(POWER_BUTTON_GPIO, 0);
        rtc_gpio_pullup_en(POWER_BUTTON_GPIO);
        rtc_gpio_pulldown_dis(POWER_BUTTON_GPIO);

        // Let the backlight fade out before sleeping.
        vTaskDelay(pdMS_TO_TICKS(500));
        esp_deep_sleep_start();
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            if (power_save_timer_ != nullptr) {
                power_save_timer_->WakeUp();
            }
            auto& app = Application::GetInstance();
            if (GetNetworkType() == NetworkType::WIFI) {
                if (app.GetDeviceState() == kDeviceStateStarting) {
                    auto& wifi_board = static_cast<WifiBoard&>(GetCurrentBoard());
                    wifi_board.EnterWifiConfigMode();
                    return;
                }
            }
            app.ToggleChatState();
        });

        boot_button_.OnLongPress([this]() {
            if (power_save_timer_ != nullptr) {
                power_save_timer_->WakeUp();
            }
            auto& app = Application::GetInstance();
            if (GetNetworkType() == NetworkType::WIFI &&
                app.GetDeviceState() == kDeviceStateStarting) {
                auto& wifi_board = static_cast<WifiBoard&>(GetCurrentBoard());
                wifi_board.EnterWifiConfigMode();
            }
        });

        boot_button_.OnDoubleClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting ||
                app.GetDeviceState() == kDeviceStateWifiConfiguring) {
                SwitchNetworkType();
            }
        });

        power_button_.OnClick([this]() {
            if (power_save_timer_ != nullptr) {
                power_save_timer_->WakeUp();
            }
            if (screen_off_) {
                screen_off_ = false;
                GetBacklight()->RestoreBrightness();
            } else if (display_sleeping_) {
                // WakeUp() already restored the dimmed display.
            } else {
                screen_off_ = true;
                GetBacklight()->SetBrightness(0);
            }
        });

        power_button_.OnLongPress([this]() {
            Shutdown();
        });
    }

public:
    CherryY2Board()
        : DualNetworkBoard(ML307_TX_PIN, ML307_RX_PIN, GPIO_NUM_NC, 0),
          boot_button_(BOOT_BUTTON_GPIO),
          power_button_(POWER_BUTTON_GPIO) {
        ESP_LOGI(TAG, "Initializing Cherry-Y2 board");
        InitializePowerLatch();
        InitializeI2c();
        InitializePca9557();
        InitializeSpi();
        InitializeSharedReset();
        InitializeSt7789Display();
        InitializeTouch();
        InitializeBatteryAdc();
        InitializeSdCard();
        InitializePowerSaveTimer();
        InitializeButtons();
        UpdateBatteryStatus();
        InitializeTimers();
        GetBacklight()->RestoreBrightness();
    }

    ~CherryY2Board() {
        if (pca_poll_timer_ != nullptr) {
            esp_timer_stop(pca_poll_timer_);
            esp_timer_delete(pca_poll_timer_);
        }
        if (battery_timer_ != nullptr) {
            esp_timer_stop(battery_timer_);
            esp_timer_delete(battery_timer_);
        }
        if (battery_adc_ != nullptr) {
            adc_oneshot_del_unit(battery_adc_);
        }
        if (battery_adc_calibrated_ && battery_adc_cali_ != nullptr) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
            adc_cali_delete_scheme_curve_fitting(battery_adc_cali_);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
            adc_cali_delete_scheme_line_fitting(battery_adc_cali_);
#endif
        }
    }

    virtual AudioCodec* GetAudioCodec() override {
        static NoAudioCodecDuplex audio_codec(
            AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual bool GetBatteryLevel(int& level, bool& charging, bool& discharging) override {
        level = battery_level_;
        charging = charging_;
        discharging = !charging_;
        return true;
    }

    virtual void SetPowerSaveLevel(PowerSaveLevel level) override {
        if (level != PowerSaveLevel::LOW_POWER && power_save_timer_ != nullptr) {
            power_save_timer_->WakeUp();
        }
        DualNetworkBoard::SetPowerSaveLevel(level);
    }
};

DECLARE_BOARD(CherryY2Board);
