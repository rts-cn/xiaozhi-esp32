#include "application.h"
#include "button.h"
#include "codecs/box_audio_codec.h"
#include "config.h"
#include "wifi_board.h"

#include "display/lcd_display.h"
#include "esp_lcd_sh8601.h"
#include "lvgl.h"
#include "mcp_server.h"
#include <driver/i2c_master.h>
#include <driver/spi_common.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_touch_cst816s.h>
#include <esp_lcd_touch_ft5x06.h>
#include <esp_log.h>
#include <esp_lvgl_port.h>

#define TAG "waveshare_s3_amoled_1_43c"

static const sh8601_lcd_init_cmd_t lcd_init_cmds[] = {
    {0xFE, (uint8_t []){0x00}, 1, 0},   
    {0xC4, (uint8_t []){0x80}, 1, 0},
    {0x3A, (uint8_t []){0x55}, 1, 0},
    {0x35, (uint8_t []){0x00}, 1, 0},
    {0x53, (uint8_t []){0x20}, 1, 0},
    {0x51, (uint8_t []){0xFF}, 1, 0}, 
    {0x36, (uint8_t []){0xC0}, 1, 0}, 
    {0x63, (uint8_t []){0xFF}, 1, 0},
    {0x2A, (uint8_t []){0x00,0x06,0x01,0xD7}, 4, 0}, 
    {0x2B, (uint8_t []){0x00,0x00,0x01,0xD1}, 4, 0}, 
    {0x11, (uint8_t []){0x00}, 0, 100}, 
    {0x29, (uint8_t []){0x00}, 0, 0},
};

class CustomLcdDisplay : public SpiLcdDisplay {
  private:
    esp_lcd_panel_io_handle_t io_handle_;

  public:
    static void my_draw_event_cb(lv_event_t *e) {
        lv_area_t *area = (lv_area_t *) lv_event_get_param(e);

        uint16_t x1 = area->x1;
        uint16_t x2 = area->x2;
        uint16_t y1 = area->y1;
        uint16_t y2 = area->y2;

        // Round area for better performance
        area->x1 = (x1 >> 1) << 1;
        area->y1 = (y1 >> 1) << 1;
        area->x2 = ((x2 >> 1) << 1) + 1;
        area->y2 = ((y2 >> 1) << 1) + 1;
    }

    void SetMIRROR_XY(uint8_t mirror) {
        uint32_t lcd_cmd = 0x36;
        lcd_cmd &= 0xff;
        lcd_cmd <<= 8;
        lcd_cmd |= 0x02 << 24;
        uint8_t param = mirror;
        esp_lcd_panel_io_tx_param(io_handle_, lcd_cmd, &param, 1);
    }

    CustomLcdDisplay(esp_lcd_panel_io_handle_t io_handle, esp_lcd_panel_handle_t panel_handle, int width, int height, int offset_x, int offset_y, bool mirror_x, bool mirror_y, bool swap_xy) : 
    SpiLcdDisplay(io_handle, panel_handle, width, height, offset_x, offset_y, mirror_x, mirror_y, swap_xy), 
    io_handle_(io_handle) {
        SetMIRROR_XY(0xC0); // Rotate 180 degrees - this is safe as it only operates on hardware
    }

    virtual void SetupUI() override {
        // Call parent SetupUI() first to create all lvgl objects
        SpiLcdDisplay::SetupUI();
        DisplayLockGuard lock(this);
        lv_display_add_event_cb(display_, my_draw_event_cb, LV_EVENT_INVALIDATE_AREA, NULL);

        // Shift the whole UI up, keeping the status bar in place: LVGL ignores
        // translate on the screen object itself, so shift the other top-level children.
        ShiftContentVertically(-84);
    }
};

class CustomBoard : public WifiBoard {
  private:
    i2c_master_bus_handle_t   i2c_bus_;
    Button                    boot_button_;
    esp_lcd_panel_handle_t    panel_handle = NULL;
    esp_lcd_panel_io_handle_t io_handle    = NULL;
    CustomLcdDisplay         *display_;
    lv_indev_t               *touch_indev           = NULL;
    i2c_master_dev_handle_t   disp_touch_dev_handle = NULL;
    lv_obj_t                 *volume_toast_         = nullptr;
    lv_obj_t                 *volume_label_         = nullptr;
    lv_timer_t               *volume_toast_timer_   = nullptr;

    void InitializeI2c() {
        i2c_master_bus_config_t i2c_bus_cfg      = {};
        i2c_bus_cfg.i2c_port                     = I2C_NUM_0;
        i2c_bus_cfg.sda_io_num                   = AUDIO_CODEC_I2C_SDA_PIN;
        i2c_bus_cfg.scl_io_num                   = AUDIO_CODEC_I2C_SCL_PIN;
        i2c_bus_cfg.clk_source                   = I2C_CLK_SRC_DEFAULT;
        i2c_bus_cfg.glitch_ignore_cnt            = 7;
        i2c_bus_cfg.intr_priority                = 0;
        i2c_bus_cfg.trans_queue_depth            = 0;
        i2c_bus_cfg.flags.enable_internal_pullup = 1;
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    void SetDispbacklight(uint8_t backlight) {
        uint32_t lcd_cmd = 0x51;
        lcd_cmd &= 0xff;
        lcd_cmd <<= 8;
        lcd_cmd |= 0x02 << 24;
        uint8_t param = backlight;
        esp_lcd_panel_io_tx_param(io_handle, lcd_cmd, &param, 1);
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto &app = Application::GetInstance();
            // During startup (before connected), pressing BOOT button enters Wi-Fi config mode without reboot
            if (app.GetDeviceState() == kDeviceStateStarting) {
                EnterWifiConfigMode();
                return;
            }
            app.ToggleChatState();
        });
    }

    void InitializeSpi() {
        spi_bus_config_t buscfg = {};
        buscfg.data0_io_num     = LCD_D0_PIN;
        buscfg.data1_io_num     = LCD_D1_PIN;
        buscfg.sclk_io_num      = LCD_SCK_PIN;
        buscfg.data2_io_num     = LCD_D2_PIN;
        buscfg.data3_io_num     = LCD_D3_PIN;
        buscfg.max_transfer_sz  = LCD_WIDTH * LCD_HEIGHT * sizeof(uint16_t);
        ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    void InitializeLcdDisplay() {
        esp_lcd_panel_io_spi_config_t io_config = {};
        io_config.cs_gpio_num                   = LCD_CS_PIN;
        io_config.dc_gpio_num                   = GPIO_NUM_NC;
        io_config.spi_mode                      = 0;
        io_config.pclk_hz                       = 40 * 1000 * 1000;
        io_config.trans_queue_depth             = 8;
        io_config.on_color_trans_done           = NULL;
        io_config.user_ctx                      = NULL;
        io_config.lcd_cmd_bits                  = 32;
        io_config.lcd_param_bits                = 8;
        io_config.flags.quad_mode               = true;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &io_handle));

        sh8601_vendor_config_t vendor_config    = {};
        vendor_config.init_cmds                 = lcd_init_cmds;
        vendor_config.init_cmds_size            = sizeof(lcd_init_cmds) / sizeof(lcd_init_cmds[0]);
        vendor_config.flags.use_qspi_interface = 1;

        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num             = LCD_RST_PIN;
        panel_config.rgb_ele_order              = LCD_RGB_ELEMENT_ORDER_RGB;
        panel_config.bits_per_pixel             = 16;
        panel_config.vendor_config              = &vendor_config;

        ESP_ERROR_CHECK(esp_lcd_new_panel_sh8601(io_handle, &panel_config, &panel_handle));
        esp_lcd_panel_set_gap(panel_handle, 0x08, 0x00);
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));

        display_ = new CustomLcdDisplay(io_handle, panel_handle, LCD_WIDTH, LCD_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);
    }

    void InitializeTouch() {
        esp_lcd_touch_config_t tp_cfg = {
            .x_max = LCD_WIDTH - 1,
            .y_max = LCD_HEIGHT - 1,
            .rst_gpio_num = TP_RST_PIN,
            .int_gpio_num = TP_INT_PIN,
            .levels = {
                .reset = 0,
                .interrupt = 0,
            },
            .flags = {
                // 面板在 CustomLcdDisplay 里做了 180° 旋转，触摸坐标同步镜像
                .swap_xy = 0,
                .mirror_x = 1,
                .mirror_y = 1,
            },
        };

        esp_lcd_touch_handle_t tp = nullptr;
        esp_lcd_panel_io_handle_t tp_io_handle = nullptr;

        esp_lcd_panel_io_i2c_config_t ft_cfg = ESP_LCD_TOUCH_IO_I2C_FT5x06_CONFIG();
        ft_cfg.scl_speed_hz = 400 * 1000;
        if (esp_lcd_new_panel_io_i2c(i2c_bus_, &ft_cfg, &tp_io_handle) == ESP_OK &&
            esp_lcd_touch_new_i2c_ft5x06(tp_io_handle, &tp_cfg, &tp) == ESP_OK) {
            ESP_LOGI(TAG, "Touch controller: FT5x06/FT3168");
        } else {
            esp_lcd_panel_io_i2c_config_t cst_cfg = {};
            cst_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_CST816S_ADDRESS;
            cst_cfg.scl_speed_hz = 400 * 1000;
            cst_cfg.control_phase_bytes = 1;
            cst_cfg.dc_bit_offset = 0;
            cst_cfg.lcd_cmd_bits = 8;
            cst_cfg.lcd_param_bits = 0;
            cst_cfg.flags.disable_control_phase = 1;
            tp_io_handle = nullptr;
            if (esp_lcd_new_panel_io_i2c(i2c_bus_, &cst_cfg, &tp_io_handle) == ESP_OK &&
                esp_lcd_touch_new_i2c_cst816s(tp_io_handle, &tp_cfg, &tp) == ESP_OK) {
                ESP_LOGI(TAG, "Touch controller: CST816x");
            } else {
                ESP_LOGW(TAG, "No supported touch controller found");
                return;
            }
        }

        const lvgl_port_touch_cfg_t touch_cfg = {
            .disp = lv_display_get_default(),
            .handle = tp,
        };
        lvgl_port_add_touch(&touch_cfg);
        ESP_LOGI(TAG, "Touch panel initialized");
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

    static void OnVolumeUpClicked(lv_event_t* e) {
        static_cast<CustomBoard*>(lv_event_get_user_data(e))->AdjustVolume(10);
    }

    static void OnVolumeDownClicked(lv_event_t* e) {
        static_cast<CustomBoard*>(lv_event_get_user_data(e))->AdjustVolume(-10);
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
                    auto* self = static_cast<CustomBoard*>(lv_timer_get_user_data(t));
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

    // 笑脸区域盖一层透明可点区域，点一下即开始/结束对话
    void InitializeEmojiTap() {
        DisplayLockGuard lock(display_);
        lv_obj_t* tap = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(tap);
        lv_obj_set_size(tap, 150, 150);
        lv_obj_align(tap, LV_ALIGN_CENTER, 0, -110);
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

    // 笑脸正下方一排： − + ，音量数值用 toast 显示
    void InitializeVolumeControls() {
        DisplayLockGuard lock(display_);
        auto codec = GetAudioCodec();
        int volume = codec != nullptr ? codec->output_volume() : 70;

        lv_obj_t* row = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(row);
        lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_align(row, LV_ALIGN_CENTER, 0, 0);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(row, 44, 0);

        auto create_button = [this](lv_obj_t* parent, const char* symbol,
                                    lv_event_cb_t callback) {
            lv_obj_t* btn = lv_button_create(parent);
            lv_obj_set_size(btn, 56, 56);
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

        volume_toast_ = lv_obj_create(lv_layer_top());
        lv_obj_remove_style_all(volume_toast_);
        lv_obj_set_size(volume_toast_, 160, 76);
        lv_obj_align(volume_toast_, LV_ALIGN_CENTER, 0, -140);
        lv_obj_set_style_bg_color(volume_toast_, lv_color_hex(0x1E1E1E), 0);
        lv_obj_set_style_bg_opa(volume_toast_, LV_OPA_70, 0);
        lv_obj_set_style_radius(volume_toast_, 24, 0);
        lv_obj_clear_flag(volume_toast_, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(volume_toast_, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(volume_toast_, LV_OBJ_FLAG_HIDDEN);

        volume_label_ = lv_label_create(volume_toast_);
        lv_label_set_text_fmt(volume_label_, LV_SYMBOL_VOLUME_MAX " %d", volume);
        lv_obj_set_style_text_font(volume_label_, &lv_font_montserrat_28, 0);
        lv_obj_set_style_text_color(volume_label_, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(volume_label_);
    }

    void InitializeTools() {
        auto &mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.disp.setbacklight", "设置屏幕亮度", PropertyList({Property("level", kPropertyTypeInteger, 0, 255)}), [this](const PropertyList &properties) -> ReturnValue {
            int level = properties["level"].value<int>();
            ESP_LOGI("setbacklight", "%d", level);
            SetDispbacklight(level);
            return true;
        });

        mcp_server.AddTool("self.disp.network", "重新配网", PropertyList(), [this](const PropertyList &) -> ReturnValue {
            EnterWifiConfigMode();
            return true;
        });
    }

  public:
    CustomBoard() : boot_button_(BOOT_BUTTON_GPIO) {
        InitializeI2c();
        InitializeSpi();
        InitializeLcdDisplay();
        display_->SetEmojiScale(200);
        // 整体上移由 CustomLcdDisplay::SetupUI 平移屏幕子对象完成
        InitializeTouch();
        InitializeEmojiTap();
        InitializeVolumeControls();
        InitializeButtons();
        InitializeTools();
    }

    virtual AudioCodec* GetAudioCodec() override {
        static BoxAudioCodec audio_codec(
            i2c_bus_, AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE, AUDIO_I2S_GPIO_MCLK,
            AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8311_ADDR, AUDIO_CODEC_ES7210_ADDR,
            AUDIO_INPUT_REFERENCE);
        return &audio_codec;
    }

    virtual Display *GetDisplay() override {
        return display_;
    }
};

DECLARE_BOARD(CustomBoard);
