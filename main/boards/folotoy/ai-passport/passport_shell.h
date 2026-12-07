#pragma once

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "lvgl.h"

#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>

class Display;

// Startup shell for the FoloToy AI Passport badge.
//
// Boots into a badge image viewer instead of the voice assistant. The OK key
// opens a menu (badge / Wi-Fi image transfer / provisioning / assistant); the
// assistant only starts once it is selected there.
//
// Badge images are JPEGs stored on the "badge" partition. They are decoded in
// blocks and streamed straight to the panel (no full-frame buffer), so a C3
// without PSRAM can show full 240x320 frames.
class PassportShell {
public:
    void Attach(Display* display, esp_lcd_panel_handle_t panel,
                esp_lcd_panel_io_handle_t panel_io);

    // Called from the board's button task. key: 0=up, 1=down, 2=ok.
    void OnKey(int key);

    // Runs on the main task. Blocks until the user selects the assistant, then
    // returns true so the caller can start it.
    bool RunStartup();

    // Filesystem location handed to the upload handlers in the .cc file.
    static const char* BadgeDir() { return "/badge"; }

private:
    enum class State { kBadge, kMenu, kWifi };
    enum class WifiAction { kTransfer, kProvision };

    static constexpr int kSlots = 5;
    static constexpr int kWidth = 240;
    static constexpr int kHeight = 320;

    static constexpr EventBits_t kBitUp = BIT0;
    static constexpr EventBits_t kBitDown = BIT1;
    static constexpr EventBits_t kBitOk = BIT2;
    static constexpr EventBits_t kBitWifi = BIT3;

    Display* display_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    EventGroupHandle_t events_ = nullptr;
    SemaphoreHandle_t draw_done_ = nullptr;
    lv_display_t* lv_disp_ = nullptr;

    State state_ = State::kBadge;
    int menu_index_ = 0;
    int badge_index_ = 0;
    int badge_count_ = 0;
    bool wifi_running_ = false;
    WifiAction wifi_action_ = WifiAction::kTransfer;
    bool wifi_inited_ = false;
    bool http_started_ = false;

    lv_obj_t* root_ = nullptr;
    lv_obj_t* overlay_ = nullptr;
    lv_obj_t* battery_ = nullptr;
    lv_obj_t* battery_icon_ = nullptr;
    lv_draw_buf_t* chip_snap_ = nullptr;
    int chip_x_ = 0;
    int chip_y_ = 0;
    int battery_level_ = -1;
    bool battery_charging_ = false;

    void BuildRoot();
    void BuildBatteryUi();
    void SetBatteryUiVisible(bool visible);
    void RaiseBatteryUi();
    bool RefreshBatteryUi();
    void UpdateChipSnapshot();
    void BlendChip(uint8_t* out, int y0, int y1);
    void ShowBadge();
    void ShowMenu();
    void ShowWifiPanel();
    void RenderOverlayText(const char* text);
    void ClearOverlay();

    int ScanSlots();
    bool DrawJpeg(int index);

    static bool ColorDoneCb(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t* edata,
                            void* user_ctx);

    void EnterWifi(WifiAction action);
    void LeaveWifi();
    void PollWifi();
    void StartHttp();
    void StopHttp();
    void OnWifiEventBit();
};
