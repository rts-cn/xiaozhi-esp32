#include "wifi_board.h"
#include "application.h"
#include "backlight.h"
#include "button.h"
#include "codecs/es8311_audio_codec.h"
#include "display/display.h"
#include "display/lcd_display.h"
#include "esp_lcd_ili9341.h"
#include "config.h"

#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_touch_ft5x06.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>

#define TAG "LcdwikiEs3c28p"

// ILI9341 厂家自定义初始化序列
static const ili9341_lcd_init_cmd_t vendor_specific_init[] = {
    {0xCF, (uint8_t []){0x00, 0xC1, 0x30}, 3, 0},
    {0xED, (uint8_t []){0x64, 0x03, 0x12, 0x81}, 4, 0},
    {0xE8, (uint8_t []){0x85, 0x00, 0x78}, 3, 0},
    {0xCB, (uint8_t []){0x39, 0x2C, 0x00, 0x34, 0x02}, 5, 0},
    {0xF7, (uint8_t []){0x20}, 1, 0},
    {0xEA, (uint8_t []){0x00, 0x00}, 2, 0},
    {0xC0, (uint8_t []){0x13}, 1, 0},
    {0xC1, (uint8_t []){0x13}, 1, 0},
    {0xC5, (uint8_t []){0x22, 0x35}, 2, 0},
    {0xC7, (uint8_t []){0xBD}, 1, 0},
    {0, (uint8_t []){0}, 0x11, 0},
    {0x36, (uint8_t []){0x08}, 1, 0},
    {0xB6, (uint8_t []){0x0A, 0xA2}, 2, 0},
    {0x3A, (uint8_t []){0x55}, 1, 0},
    {0xF6, (uint8_t []){0x01, 0x30}, 2, 0},
    {0xB1, (uint8_t []){0x00, 0x1B}, 2, 0},
    {0xF2, (uint8_t []){0x00}, 1, 0},
    {0x26, (uint8_t []){0x01}, 1, 0},
    {0xE0, (uint8_t []){0x0F, 0x35, 0x31, 0x0B, 0x0E, 0x06, 0x49, 0xA7, 0x33, 0x07, 0x0F, 0x03, 0x0C, 0x0A, 0x00}, 15, 0},
    {0xE1, (uint8_t []){0x00, 0x0A, 0x0F, 0x04, 0x11, 0x08, 0x36, 0x58, 0x4D, 0x07, 0x10, 0x0C, 0x32, 0x34, 0x0F}, 15, 0},
    {0, (uint8_t []){0}, 0x11, 0},
    {0, (uint8_t []){0}, 0x29, 0},
};

class LcdwikiEs3c28pBoard : public WifiBoard {
private:
    i2c_master_bus_handle_t i2c_bus_;
    Button boot_button_;
    LcdDisplay* display_ = nullptr;
    lv_obj_t* volume_toast_ = nullptr;
    lv_obj_t* volume_label_ = nullptr;
    lv_timer_t* volume_toast_timer_ = nullptr;

    void InitializeI2c() {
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
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = DISPLAY_SPI_MOSI_PIN;
        buscfg.miso_io_num = DISPLAY_SPI_MISO_PIN;
        buscfg.sclk_io_num = DISPLAY_SPI_SCK_PIN;
        buscfg.quadwp_io_num = GPIO_NUM_NC;
        buscfg.quadhd_io_num = GPIO_NUM_NC;
        buscfg.max_transfer_sz = DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    // 板上功放使能脚，低电平使能
    void InitializeAudioPaEnable() {
        gpio_config_t io_conf = {};
        io_conf.pin_bit_mask = (1ULL << AUDIO_PA_ENABLE_PIN);
        io_conf.mode = GPIO_MODE_OUTPUT;
        io_conf.pull_up_en = GPIO_PULLUP_DISABLE;
        io_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        io_conf.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&io_conf);
        gpio_set_level(AUDIO_PA_ENABLE_PIN, 0);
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

        boot_button_.OnLongPress([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() != kDeviceStateWifiConfiguring) {
                ESP_LOGI(TAG, "BOOT long press: entering WiFi config mode");
                EnterWifiConfigMode();
            }
        });
    }

    void InitializeTouch() {
        esp_lcd_touch_handle_t tp = nullptr;
        esp_lcd_touch_config_t tp_cfg = {
            .x_max = DISPLAY_WIDTH,
            .y_max = DISPLAY_HEIGHT,
            .rst_gpio_num = TOUCH_RST_PIN,
            .int_gpio_num = TOUCH_INT_PIN,
            .levels = {
                .reset = 0,
                .interrupt = 0,
            },
            .flags = {
                .swap_xy = 0,
                .mirror_x = 0,
                .mirror_y = 0,
            },
        };
        esp_lcd_panel_io_handle_t tp_io_handle = nullptr;
        esp_lcd_panel_io_i2c_config_t tp_io_config = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
        tp_io_config.scl_speed_hz = 400 * 1000;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c_bus_, &tp_io_config, &tp_io_handle));
        ESP_LOGI(TAG, "Initialize touch controller FT6336");
        ESP_ERROR_CHECK(esp_lcd_touch_new_i2c_ft5x06(tp_io_handle, &tp_cfg, &tp));

        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp = lv_display_get_default(),
            .handle = tp,
        };
        lvgl_port_add_touch(&touch_cfg);
    }

    void AdjustVolume(int delta) {
        auto codec = GetAudioCodec();
        if (codec == nullptr) {
            return;
        }
        int volume = codec->output_volume() + delta;
        if (volume < 0) {
            volume = 0;
        } else if (volume > 100) {
            volume = 100;
        }
        codec->SetOutputVolume(volume);
        ShowVolumeToast(volume);
    }

    // 调整音量时在屏幕上方弹出提示，1.5 秒后自动隐藏
    void ShowVolumeToast(int volume) {
        if (volume_toast_ == nullptr || volume_label_ == nullptr) {
            return;
        }
        lv_label_set_text_fmt(volume_label_, LV_SYMBOL_VOLUME_MAX " %d", volume);
        lv_obj_clear_flag(volume_toast_, LV_OBJ_FLAG_HIDDEN);
        if (volume_toast_timer_ == nullptr) {
            volume_toast_timer_ = lv_timer_create(
                [](lv_timer_t* t) {
                    auto* self = static_cast<LcdwikiEs3c28pBoard*>(lv_timer_get_user_data(t));
                    if (self->volume_toast_ != nullptr) {
                        lv_obj_add_flag(self->volume_toast_, LV_OBJ_FLAG_HIDDEN);
                    }
                    self->volume_toast_timer_ = nullptr;
                    lv_timer_del(t);
                },
                1500, this);
        } else {
            lv_timer_reset(volume_toast_timer_);
        }
    }

    static void OnVolumeUpClicked(lv_event_t* e) {
        static_cast<LcdwikiEs3c28pBoard*>(lv_event_get_user_data(e))->AdjustVolume(10);
    }

    static void OnVolumeDownClicked(lv_event_t* e) {
        static_cast<LcdwikiEs3c28pBoard*>(lv_event_get_user_data(e))->AdjustVolume(-10);
    }

    // 笑脸区域盖一层透明可点区域，点一下即开始/结束对话
    void InitializeEmojiTap() {
        DisplayLockGuard lock(display_);
        lv_obj_t* tap = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(tap);
        lv_obj_set_size(tap, 150, 150);
        lv_obj_align(tap, LV_ALIGN_CENTER, 0, 0);
        lv_obj_clear_flag(tap, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(tap, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_opa(tap, LV_OPA_TRANSP, 0);
        lv_obj_add_event_cb(
            tap,
            [](lv_event_t* e) {
                ESP_LOGI(TAG, "Emoji tapped: toggle chat state");
                Application::GetInstance().ToggleChatState();
            },
            LV_EVENT_CLICKED, nullptr);
    }

    // 笑脸正下方一排： − + （靠得很近），音量数值用 toast 显示
    void InitializeVolumeControls() {
        DisplayLockGuard lock(display_);
        auto codec = GetAudioCodec();
        int volume = codec != nullptr ? codec->output_volume() : 70;

        lv_obj_t* row = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_align(row, LV_ALIGN_CENTER, 0, 88);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 6, 0);

        auto create_button = [this](lv_obj_t* parent, const char* symbol, lv_event_cb_t callback) {
            lv_obj_t* btn = lv_button_create(parent);
            lv_obj_set_size(btn, 48, 48);
            lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
            lv_obj_set_style_bg_color(btn, lv_color_hex(0x1E1E1E), 0);
            lv_obj_set_style_bg_opa(btn, LV_OPA_60, 0);
            lv_obj_set_style_border_width(btn, 0, 0);
            lv_obj_set_style_shadow_width(btn, 0, 0);
            lv_obj_set_style_pad_all(btn, 0, 0);

            lv_obj_t* label = lv_label_create(btn);
            lv_label_set_text(label, symbol);
            lv_obj_set_style_text_font(label, &lv_font_montserrat_28, 0);
            lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), 0);
            lv_obj_center(label);

            lv_obj_add_event_cb(btn, callback, LV_EVENT_CLICKED, this);
        };

        create_button(row, LV_SYMBOL_MINUS, OnVolumeDownClicked);
        create_button(row, LV_SYMBOL_PLUS, OnVolumeUpClicked);

        // 音量 toast，默认隐藏
        volume_toast_ = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(volume_toast_);
        lv_obj_set_size(volume_toast_, 132, 64);
        lv_obj_align(volume_toast_, LV_ALIGN_CENTER, 0, -96);
        lv_obj_set_style_bg_color(volume_toast_, lv_color_hex(0x1E1E1E), 0);
        lv_obj_set_style_bg_opa(volume_toast_, LV_OPA_70, 0);
        lv_obj_set_style_radius(volume_toast_, 20, 0);
        lv_obj_clear_flag(volume_toast_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(volume_toast_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(volume_toast_, LV_OBJ_FLAG_HIDDEN);

        volume_label_ = lv_label_create(volume_toast_);
        lv_label_set_text_fmt(volume_label_, LV_SYMBOL_VOLUME_MAX " %d", volume);
        lv_obj_set_style_text_font(volume_label_, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(volume_label_, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(volume_label_);
    }

    void InitializeIli9341Display() {
        esp_lcd_panel_io_handle_t panel_io = nullptr;
        esp_lcd_panel_handle_t panel = nullptr;

        ESP_LOGD(TAG, "Install panel IO");
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num = DISPLAY_SPI_CS_PIN;
        io_config.dc_gpio_num = DISPLAY_DC_PIN;
        io_config.spi_mode = DISPLAY_SPI_MODE;
        io_config.pclk_hz = 40 * 1000 * 1000;
        io_config.trans_queue_depth = 10;
        io_config.lcd_cmd_bits = 8;
        io_config.lcd_param_bits = 8;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &panel_io));

        ESP_LOGD(TAG, "Install LCD driver");
        const ili9341_vendor_config_t vendor_config = {
            .init_cmds = &vendor_specific_init[0],
            .init_cmds_size = sizeof(vendor_specific_init) / sizeof(ili9341_lcd_init_cmd_t),
        };

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_RST_PIN;
        panel_config.flags.reset_active_high = 1;
        panel_config.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel = 16;
        panel_config.vendor_config = (void *)&vendor_config;
        ESP_ERROR_CHECK(esp_lcd_new_panel_ili9341(panel_io, &panel_config, &panel));

        esp_lcd_panel_reset(panel);
        esp_lcd_panel_init(panel);
        esp_lcd_panel_invert_color(panel, true);
        esp_lcd_panel_swap_xy(panel, DISPLAY_SWAP_XY);
        esp_lcd_panel_mirror(panel, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
        esp_lcd_panel_disp_on_off(panel, true);

        display_ = new SpiLcdDisplay(panel_io, panel,
            DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y,
            DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

public:
    LcdwikiEs3c28pBoard() : boot_button_(BOOT_BUTTON_GPIO) {
        InitializeI2c();
        InitializeSpi();
        InitializeAudioPaEnable();
        InitializeIli9341Display();
        InitializeTouch();
        InitializeEmojiTap();
        InitializeVolumeControls();
        InitializeButtons();
        GetBacklight()->SetBrightness(100);
    }

    virtual AudioCodec* GetAudioCodec() override {
        static Es8311AudioCodec audio_codec(
            i2c_bus_,
            I2C_NUM_0,
            AUDIO_INPUT_SAMPLE_RATE,
            AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK,
            AUDIO_I2S_GPIO_WS,
            AUDIO_I2S_GPIO_DOUT,
            AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN,
            AUDIO_CODEC_ES8311_ADDR,
            true,
            true);
        return &audio_codec;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }
};

DECLARE_BOARD(LcdwikiEs3c28pBoard);
