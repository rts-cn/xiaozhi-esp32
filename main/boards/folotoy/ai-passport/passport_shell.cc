#include "passport_shell.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>

#include "display/display.h"
#include "board.h"
#include "portal_settings.h"
#include "ssid_manager.h"
#include "wifi_manager.h"
#include "assets/lang_config.h"

#include <esp_heap_caps.h>
#include <esp_http_server.h>
#include <esp_jpeg_dec.h>
#include <esp_log.h>
#include <esp_spiffs.h>
#include <esp_timer.h>
#include "esp_lvgl_port.h"
#include "freertos/semphr.h"
#include "material_symbols.h"

// Same icon set the assistant's status bar uses on this board (20 px).
LV_FONT_DECLARE(BUILTIN_ICON_FONT);

#define TAG "PassportShell"

namespace {

httpd_handle_t g_http = nullptr;

// The request URI may carry a query string (e.g. "/img/1?t=123"), so the slot
// must be read right after the path prefix, not from the last character.
int SlotFromUri(const char* uri, const char* prefix) {
    const char* p = strstr(uri, prefix);
    if (p == nullptr) {
        return -1;
    }
    p += strlen(prefix);
    if (*p >= '0' && *p <= '9') {
        return *p - '0';
    }
    return -1;
}

const char* kPage = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1">
<style>
body{font-family:sans-serif;margin:12px;background:#111;color:#eee}
.row{display:flex;align-items:center;gap:10px;margin:10px 0}
.thumb{width:72px;height:96px;object-fit:contain;background:#000;border:1px solid #444}
#ed{position:fixed;inset:0;background:#000d;display:none;flex-direction:column;align-items:center;justify-content:center;gap:8px}
canvas{width:240px;height:320px;background:#fff;touch-action:none;border:1px solid #666}
button{font-size:16px;padding:6px 14px}
</style></head><body>
<h3>Badge upload</h3>
<p>点“选择”挑图，拖动/缩放取景到 240×320，再上传。槽位从 S0 连续填，1 张即可。</p>
<div id=slots></div>
<div id=ed>
<canvas id=cv width=240 height=320></canvas>
<input id=zoom type=range min=100 max=400 value=100 style="width:240px">
<div><button onclick=up()>上传</button> <button onclick=closeEd()>取消</button></div>
<pre id=msg></pre>
</div>
<script>
let N=5,cur=-1,img=new Image(),minSc=1,sc=1,ox=0,oy=0,drag=null;
const cv=document.getElementById('cv'),cx=cv.getContext('2d'),ed=document.getElementById('ed');
const msg=document.getElementById('msg'),zoom=document.getElementById('zoom'),box=document.getElementById('slots');
for(let i=0;i<N;i++){
 let d=document.createElement('div');d.className='row';
 d.innerHTML='<b>S'+i+'</b><img class=thumb id=th'+i+' src="/img/'+i+'?t=0"><input type=file accept=image/jpeg>';
 let im=d.querySelector('img');im.onerror=function(){this.style.visibility='hidden';};im.onload=function(){this.style.visibility='visible';};
 let inp=d.querySelector('input');inp.onchange=(e)=>{let f=e.target.files[0];if(f)pick(i,f);};
 box.appendChild(d);
}
function pick(i,f){cur=i;const u=URL.createObjectURL(f);img.onload=()=>{URL.revokeObjectURL(u);
 minSc=Math.max(240/img.width,320/img.height);sc=minSc;ox=(240-img.width*sc)/2;oy=(320-img.height*sc)/2;
 zoom.value=100;msg.textContent='';ed.style.display='flex';draw();};img.src=u;}
function clamp(){const w=img.width*sc,h=img.height*sc;ox=Math.min(0,Math.max(240-w,ox));oy=Math.min(0,Math.max(320-h,oy));}
function draw(){cx.fillStyle='#fff';cx.fillRect(0,0,240,320);cx.drawImage(img,ox,oy,img.width*sc,img.height*sc);}
zoom.oninput=()=>{const old=sc;sc=minSc*zoom.value/100;ox-=(img.width*(sc-old))/2;oy-=(img.height*(sc-old))/2;clamp();draw();};
cv.addEventListener('pointerdown',e=>{drag={x:e.clientX,y:e.clientY,ox:ox,oy:oy};cv.setPointerCapture(e.pointerId);});
cv.addEventListener('pointermove',e=>{if(!drag)return;const r=cv.getBoundingClientRect();const sx=cv.width/r.width,sy=cv.height/r.height;ox=drag.ox+(e.clientX-drag.x)*sx;oy=drag.oy+(e.clientY-drag.y)*sy;clamp();draw();});
cv.addEventListener('pointerup',()=>drag=null);cv.addEventListener('pointercancel',()=>drag=null);
function up(){msg.textContent='上传中...';cv.toBlob(b=>{fetch('/u/'+cur,{method:'POST',body:b}).then(r=>r.text()).then(t=>{msg.textContent=t;let th=document.getElementById('th'+cur);th.src='/img/'+cur+'?t='+Date.now();setTimeout(closeEd,700);}).catch(e=>msg.textContent='失败:'+e);},'image/jpeg',0.9);}
function closeEd(){ed.style.display='none';}
</script></body></html>)HTML";

esp_err_t root_get(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, kPage, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t upload_post(httpd_req_t* req) {
    int slot = SlotFromUri(req->uri, "/u/");
    if (slot < 0 || slot >= 5) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad slot");
        return ESP_FAIL;
    }
    char path[32];
    snprintf(path, sizeof(path), "%s/%d.jpg", PassportShell::BadgeDir(), slot);
    FILE* f = fopen(path, "wb");
    if (f == nullptr) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "open failed");
        return ESP_FAIL;
    }
    char buf[1024];
    int remaining = req->content_len;
    int total = 0;
    while (remaining > 0) {
        int to_read = remaining > (int)sizeof(buf) ? (int)sizeof(buf) : remaining;
        int r = httpd_req_recv(req, buf, to_read);
        if (r <= 0) {
            if (r == HTTPD_SOCK_ERR_TIMEOUT) {
                continue;
            }
            fclose(f);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "recv failed");
            return ESP_FAIL;
        }
        if (fwrite(buf, 1, r, f) != (size_t)r) {
            fclose(f);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "write failed");
            return ESP_FAIL;
        }
        total += r;
        remaining -= r;
    }
    fclose(f);
    struct stat st;
    long written = (stat(path, &st) == 0) ? (long)st.st_size : -1;
    char msg[64];
    snprintf(msg, sizeof(msg), "OK recv=%d size=%ld", total, written);
    ESP_LOGI(TAG, "upload slot %d: recv=%d file_size=%ld", slot, total, written);
    httpd_resp_send(req, msg, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

esp_err_t img_get(httpd_req_t* req) {
    int slot = SlotFromUri(req->uri, "/img/");
    char path[32];
    snprintf(path, sizeof(path), "%s/%d.jpg", PassportShell::BadgeDir(), slot);
    FILE* f = (slot < 0 || slot >= 5) ? nullptr : fopen(path, "rb");
    if (f == nullptr) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "no image");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "image/jpeg");
    char buf[1024];
    size_t r;
    while ((r = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (httpd_resp_send_chunk(req, buf, r) != ESP_OK) {
            fclose(f);
            return ESP_FAIL;
        }
    }
    fclose(f);
    httpd_resp_send_chunk(req, nullptr, 0);
    return ESP_OK;
}

esp_err_t ls_get(httpd_req_t* req) {
    char out[256];
    int n = 0;
    for (int i = 0; i < 5; i++) {
        char path[32];
        snprintf(path, sizeof(path), "%s/%d.jpg", PassportShell::BadgeDir(), i);
        struct stat st;
        if (stat(path, &st) == 0) {
            n += snprintf(out + n, sizeof(out) - n, "%d: %ld\n", i, (long)st.st_size);
        } else {
            n += snprintf(out + n, sizeof(out) - n, "%d: -\n", i);
        }
    }
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_send(req, out, n);
    return ESP_OK;
}

}  // namespace

void PassportShell::Attach(Display* display, esp_lcd_panel_handle_t panel,
                           esp_lcd_panel_io_handle_t panel_io) {
    display_ = display;
    panel_ = panel;
    panel_io_ = panel_io;
}

// Chain the panel IO completion callback: keep LVGL's flush-ready working (we
// replace the callback esp_lvgl_port registered) and signal block transfers.
bool PassportShell::ColorDoneCb(esp_lcd_panel_io_handle_t io,
                                esp_lcd_panel_io_event_data_t* edata, void* user_ctx) {
    auto* self = static_cast<PassportShell*>(user_ctx);
    if (self->lv_disp_ != nullptr) {
        lvgl_port_flush_ready(self->lv_disp_);
    }
    BaseType_t woken = pdFALSE;
    if (self->draw_done_ != nullptr) {
        xSemaphoreGiveFromISR(self->draw_done_, &woken);
    }
    return woken == pdTRUE;
}

void PassportShell::OnKey(int key) {
    if (events_ == nullptr) {
        return;
    }
    EventBits_t bit = key == 0 ? kBitUp : (key == 1 ? kBitDown : kBitOk);
    xEventGroupSetBits(events_, bit);
}

void PassportShell::BuildRoot() {
    DisplayLockGuard lock(display_);
    root_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, kWidth, kHeight);
    lv_obj_set_pos(root_, 0, 0);
    lv_obj_set_style_bg_color(root_, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_clear_flag(root_, LV_OBJ_FLAG_SCROLLABLE);

    BuildBatteryUi();
}

// Battery pill in the top-right corner, mirroring the assistant status bar.
// It lives on root_ rather than in the overlay so it survives state changes;
// callers raise it again after creating an overlay.
//
// On the badge frame the pill cannot be drawn by LVGL: the frame is pushed to
// the panel outside the renderer, and LVGL has no copy of it, so any partial
// refresh would leave a black rectangle around the rounded corners. Instead the
// pill is snapshotted with an alpha channel and blended into the JPEG rows.
void PassportShell::BuildBatteryUi() {
    battery_ = lv_obj_create(root_);
    lv_obj_remove_style_all(battery_);
    lv_obj_set_size(battery_, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_align(battery_, LV_ALIGN_TOP_RIGHT, -6, 6);
    lv_obj_set_style_bg_color(battery_, lv_color_hex(0x262626), 0);
    lv_obj_set_style_bg_opa(battery_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(battery_, 34, 0);
    lv_obj_set_style_pad_all(battery_, 4, 0);
    lv_obj_clear_flag(battery_, LV_OBJ_FLAG_SCROLLABLE);

    battery_icon_ = lv_label_create(battery_);
    lv_obj_set_style_text_font(battery_icon_, &BUILTIN_ICON_FONT, 0);
    lv_obj_set_style_text_color(battery_icon_, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(battery_icon_, MATERIAL_SYMBOLS_BATTERY_ANDROID_FRAME_FULL);
    lv_obj_center(battery_icon_);
}

void PassportShell::SetBatteryUiVisible(bool visible) {
    if (battery_ == nullptr) {
        return;
    }
    if (visible) {
        lv_obj_remove_flag(battery_, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(battery_, LV_OBJ_FLAG_HIDDEN);
    }
}

void PassportShell::RaiseBatteryUi() {
    if (battery_ != nullptr) {
        lv_obj_move_foreground(battery_);
    }
}

// Returns true when the displayed icon changed.
bool PassportShell::RefreshBatteryUi() {
    if (battery_ == nullptr) {
        return false;
    }
    int level = 0;
    bool charging = false, discharging = false;
    if (!Board::GetInstance().GetBatteryLevel(level, charging, discharging)) {
        return false;
    }
    if (level == battery_level_ && charging == battery_charging_) {
        return false;
    }
    battery_level_ = level;
    battery_charging_ = charging;

    const char* icon;
    if (charging) {
        icon = MATERIAL_SYMBOLS_BATTERY_ANDROID_FRAME_BOLT;
    } else {
        static const char* const kLevels[] = {
            MATERIAL_SYMBOLS_BATTERY_ANDROID_0,
            MATERIAL_SYMBOLS_BATTERY_ANDROID_FRAME_1,
            MATERIAL_SYMBOLS_BATTERY_ANDROID_FRAME_2,
            MATERIAL_SYMBOLS_BATTERY_ANDROID_FRAME_3,
            MATERIAL_SYMBOLS_BATTERY_ANDROID_FRAME_4,
            MATERIAL_SYMBOLS_BATTERY_ANDROID_FRAME_5,
            MATERIAL_SYMBOLS_BATTERY_ANDROID_FRAME_6,
            MATERIAL_SYMBOLS_BATTERY_ANDROID_FRAME_FULL,
        };
        int index = level <= 0 ? 0 : (level >= 100 ? 7 : 1 + (level - 1) * 6 / 99);
        icon = kLevels[index];
    }
    bool low = !charging && level <= 20;
    lv_color_t color = low ? lv_color_hex(0xFF5A5A) : lv_color_hex(0xFFFFFF);

    DisplayLockGuard lock(display_);
    lv_label_set_text(battery_icon_, icon);
    lv_obj_set_style_text_color(battery_icon_, color, 0);
    // In badge mode the pill is hidden and only lives in the snapshot; the
    // caller repaints the frame, which re-blends it. Invalidating here would
    // let LVGL paint a black box over the photo.
    if (state_ != State::kBadge) {
        lv_obj_invalidate(battery_);
    }
    return true;
}

// Render the pill into an ARGB8888 buffer so its rounded corners keep the
// frame visible underneath. Caller holds the display lock and has made the pill
// visible (LVGL skips hidden objects).
void PassportShell::UpdateChipSnapshot() {
    if (battery_ == nullptr) {
        return;
    }
    if (chip_snap_ != nullptr) {
        lv_draw_buf_destroy(chip_snap_);
        chip_snap_ = nullptr;
    }
    lv_obj_update_layout(battery_);
    lv_draw_buf_t* buf = lv_snapshot_create_draw_buf(battery_, LV_COLOR_FORMAT_ARGB8888);
    if (buf == nullptr) {
        ESP_LOGW(TAG, "chip snapshot alloc failed");
        return;
    }
    // Transparent background: the snapshot path only clears the buffer when it
    // has to draw a parent, so the corners must be zeroed by hand.
    lv_draw_buf_clear(buf, NULL);
    if (lv_snapshot_take_to_draw_buf(battery_, LV_COLOR_FORMAT_ARGB8888, buf) != LV_RESULT_OK) {
        ESP_LOGW(TAG, "chip snapshot failed");
        lv_draw_buf_destroy(buf);
        return;
    }
    lv_area_t coords;
    lv_obj_get_coords(battery_, &coords);
    // The snapshot is padded by the object's ext draw size, so its origin sits
    // that many pixels up/left of the object's top-left corner.
    int32_t ext = lv_obj_calculate_ext_draw_size(battery_, LV_PART_MAIN);
    chip_snap_ = buf;
    chip_x_ = coords.x1 - ext;
    chip_y_ = coords.y1 - ext;
}

// Alpha-blend the chip over rows [y0, y1) of a decoded RGB565 big-endian frame.
void PassportShell::BlendChip(uint8_t* out, int y0, int y1) {
    if (chip_snap_ == nullptr) {
        return;
    }
    const int cw = chip_snap_->header.w;
    const int ch = chip_snap_->header.h;
    const int x0 = chip_x_ < 0 ? 0 : chip_x_;
    const int x1 = chip_x_ + cw > kWidth ? kWidth : chip_x_ + cw;
    const int top = y0 > chip_y_ ? y0 : chip_y_;
    const int bottom = y1 < chip_y_ + ch ? y1 : chip_y_ + ch;
    if (x0 >= x1 || top >= bottom) {
        return;
    }
    const uint32_t stride = chip_snap_->header.stride;
    for (int y = top; y < bottom; y++) {
        const uint8_t* src = chip_snap_->data + (uint32_t)(y - chip_y_) * stride +
                             (uint32_t)(x0 - chip_x_) * 4;
        uint8_t* dst = out + (size_t)(y - y0) * kWidth * 2 + (size_t)x0 * 2;
        for (int x = x0; x < x1; x++, src += 4, dst += 2) {
            uint32_t a = src[3];  // BGRA in memory
            if (a == 0) {
                continue;
            }
            uint8_t b = src[0], g = src[1], r = src[2];
            if (a == 255) {
                dst[0] = (uint8_t)((r & 0xF8) | (g >> 5));
                dst[1] = (uint8_t)(((g & 0x1C) << 3) | (b >> 3));
                continue;
            }
            // Destination is big-endian RGB565.
            uint16_t dv = (uint16_t)((dst[0] << 8) | dst[1]);
            int dr5 = (dv >> 11) & 0x1F, dg6 = (dv >> 5) & 0x3F, db5 = dv & 0x1F;
            int dr = (dr5 << 3) | (dr5 >> 2);
            int dg = (dg6 << 2) | (dg6 >> 4);
            int db = (db5 << 3) | (db5 >> 2);
            uint32_t ia = 255 - a;
            int rr = (int)((r * a + dr * ia) / 255);
            int gg = (int)((g * a + dg * ia) / 255);
            int bb = (int)((b * a + db * ia) / 255);
            dst[0] = (uint8_t)((rr & 0xF8) | (gg >> 5));
            dst[1] = (uint8_t)(((gg & 0x1C) << 3) | (bb >> 3));
        }
    }
}

void PassportShell::ClearOverlay() {
    if (overlay_ != nullptr) {
        lv_obj_del(overlay_);
        overlay_ = nullptr;
    }
}

void PassportShell::RenderOverlayText(const char* text) {
    ClearOverlay();
    overlay_ = lv_obj_create(root_);
    lv_obj_remove_style_all(overlay_);
    lv_obj_set_size(overlay_, kWidth, kHeight);
    lv_obj_set_pos(overlay_, 0, 0);
    lv_obj_set_style_bg_color(overlay_, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(overlay_, LV_OPA_80, 0);
    lv_obj_clear_flag(overlay_, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* label = lv_label_create(overlay_);
    lv_label_set_text(label, text);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, kWidth - 40);
    lv_obj_set_style_text_color(label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(label);
    SetBatteryUiVisible(true);
    RaiseBatteryUi();
}

int PassportShell::ScanSlots() {
    int n = 0;
    for (int i = 0; i < kSlots; i++) {
        char path[32];
        snprintf(path, sizeof(path), "%s/%d.jpg", BadgeDir(), i);
        struct stat st;
        if (stat(path, &st) != 0 || (long)st.st_size <= 0) {
            break;
        }
        n++;
    }
    return n;
}

// Decode the JPEG in blocks and stream each block straight to the panel. This
// avoids holding a full 240x320 RGB565 frame in RAM.
bool PassportShell::DrawJpeg(int index) {
    char path[32];
    snprintf(path, sizeof(path), "%s/%d.jpg", BadgeDir(), index);
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 512 * 1024) {
        fclose(f);
        return false;
    }
    uint8_t* jpg = static_cast<uint8_t*>(heap_caps_malloc(size, MALLOC_CAP_8BIT));
    if (jpg == nullptr) {
        fclose(f);
        ESP_LOGE(TAG, "jpg buffer %ld failed (free %u)", size,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
        return false;
    }
    size_t got = fread(jpg, 1, size, f);
    fclose(f);
    if (got != (size_t)size) {
        heap_caps_free(jpg);
        return false;
    }

    bool ok = false;
    jpeg_dec_config_t cfg = {};
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_BE;  // panel expects big-endian RGB565
    cfg.rotate = JPEG_ROTATE_0D;
    cfg.block_enable = true;

    jpeg_dec_handle_t dec = nullptr;
    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg open failed");
        heap_caps_free(jpg);
        return false;
    }

    jpeg_dec_io_t io = {};
    io.inbuf = jpg;
    io.inbuf_len = (int)size;
    io.inbuf_remain = 0;
    jpeg_dec_header_info_t info = {};

    if (jpeg_dec_parse_header(dec, &io, &info) != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg header parse failed");
    } else if (info.width != kWidth || info.height != kHeight) {
        ESP_LOGW(TAG, "jpg is %ux%u, need %dx%d", info.width, info.height, kWidth, kHeight);
    } else {
        int block_len = 0;
        int count = 0;
        if (jpeg_dec_get_outbuf_len(dec, &block_len) == JPEG_ERR_OK && block_len > 0 &&
            jpeg_dec_get_process_count(dec, &count) == JPEG_ERR_OK && count > 0) {
            uint8_t* out = static_cast<uint8_t*>(
                heap_caps_aligned_alloc(16, block_len, MALLOC_CAP_8BIT));
            if (out == nullptr) {
                ESP_LOGE(TAG, "block buf %d failed", block_len);
            } else {
                int y = 0;
                ok = true;
                // Drain any stale completion from the LVGL refresh done just before.
                while (draw_done_ != nullptr && xSemaphoreTake(draw_done_, 0) == pdTRUE) {
                }
                for (int i = 0; i < count; i++) {
                    io.outbuf = out;
                    io.out_size = block_len;
                    if (jpeg_dec_process(dec, &io) != JPEG_ERR_OK) {
                        ESP_LOGE(TAG, "jpeg process %d failed", i);
                        ok = false;
                        break;
                    }
                    int lines = io.out_size / (kWidth * 2);
                    if (lines <= 0) {
                        ok = false;
                        break;
                    }
                    int y_end = y + lines;
                    if (y_end > kHeight) {
                        y_end = kHeight;
                    }
                    BlendChip(out, y, y_end);
                    if (esp_lcd_panel_draw_bitmap(panel_, 0, y, kWidth, y_end, out) != ESP_OK) {
                        ok = false;
                        break;
                    }
                    // Wait until this block has left the SPI buffer before decoding
                    // the next block into the same buffer.
                    if (draw_done_ != nullptr) {
                        xSemaphoreTake(draw_done_, pdMS_TO_TICKS(200));
                    }
                    y = y_end;
                    if (y >= kHeight) {
                        break;
                    }
                }
                heap_caps_free(out);
            }
        }
    }

    jpeg_dec_close(dec);
    heap_caps_free(jpg);
    return ok;
}

void PassportShell::ShowBadge() {
    DisplayLockGuard lock(display_);
    state_ = State::kBadge;
    ClearOverlay();
    // The pill is composited into the frame instead of rendered by LVGL, so take
    // its alpha snapshot while it is visible, then hide it: a later LVGL refresh
    // would otherwise paint its bounding box over the photo.
    SetBatteryUiVisible(true);
    UpdateChipSnapshot();
    SetBatteryUiVisible(false);
    // Paint the black root to the panel first; anything LVGL had queued would
    // otherwise overwrite the directly drawn image.
    lv_obj_invalidate(root_);
    lv_refr_now(lv_display_get_default());

    badge_count_ = ScanSlots();
    if (badge_count_ == 0) {
        RenderOverlayText("No images\nOK > Wi-Fi transfer");
        return;
    }
    if (badge_index_ >= badge_count_) {
        badge_index_ = 0;
    }
    if (!DrawJpeg(badge_index_)) {
        RenderOverlayText("Decode error\n(need 240x320 JPG)");
    }
}

void PassportShell::ShowMenu() {
    DisplayLockGuard lock(display_);
    state_ = State::kMenu;
    ClearOverlay();

    overlay_ = lv_obj_create(root_);
    lv_obj_remove_style_all(overlay_);
    lv_obj_set_size(overlay_, kWidth, kHeight);
    lv_obj_set_pos(overlay_, 0, 0);
    lv_obj_set_style_bg_color(overlay_, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(overlay_, LV_OPA_80, 0);
    lv_obj_clear_flag(overlay_, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t* title = lv_label_create(overlay_);
    lv_label_set_text(title, "MENU");
    lv_obj_set_style_text_color(title, lv_color_hex(0x888888), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 24);

    static const char* items[] = {"Badge", "Wi-Fi transfer", "Provision", "Assistant"};
    for (int i = 0; i < 4; i++) {
        bool sel = (i == menu_index_);
        lv_obj_t* row = lv_label_create(overlay_);
        lv_label_set_text(row, sel ? (std::string("> ") + items[i]).c_str() : items[i]);
        lv_obj_set_style_text_color(row, sel ? lv_color_hex(0xFFFFFF) : lv_color_hex(0x777777), 0);
        lv_obj_align(row, LV_ALIGN_TOP_MID, 0, 64 + i * 40);
    }
    SetBatteryUiVisible(true);
    RaiseBatteryUi();
}

void PassportShell::ShowWifiPanel() {
    auto& wm = WifiManager::GetInstance();
    char buf[128];
    if (wm.IsConnected() && wifi_action_ == WifiAction::kTransfer) {
        snprintf(buf, sizeof(buf), "Wi-Fi OK\nhttp://%s/\n\nOK: back", wm.GetIpAddress().c_str());
    } else if (wm.IsConfigMode()) {
        snprintf(buf, sizeof(buf), "Provision AP\n%s\n%s\n\nOK: back", wm.GetApSsid().c_str(),
                 wm.GetApWebUrl().c_str());
    } else if (wifi_action_ == WifiAction::kProvision) {
        snprintf(buf, sizeof(buf), "Starting AP...\n\nOK: back");
    } else {
        snprintf(buf, sizeof(buf), "Not connected\nUse Provision\n\nOK: back");
    }
    DisplayLockGuard lock(display_);
    state_ = State::kWifi;
    RenderOverlayText(buf);
}

void PassportShell::OnWifiEventBit() {
    if (events_ != nullptr) {
        xEventGroupSetBits(events_, kBitWifi);
    }
}

void PassportShell::EnterWifi(WifiAction action) {
    wifi_action_ = action;
    auto& wm = WifiManager::GetInstance();
    if (!wm.IsInitialized()) {
        WifiManagerConfig cfg;
        cfg.ssid_prefix = "Xiaozhi";
        cfg.language = Lang::CODE;
        // Same advanced portal settings as the normal assistant flow, so the
        // provisioning page keeps the custom OTA URL (and other) fields.
        cfg.advanced_groups = MakeXiaozhiPortalSettings();
        wm.Initialize(cfg);
        wm.SetEventCallback([this](WifiEvent, const std::string&) { OnWifiEventBit(); });
        wifi_inited_ = true;
    }
    if (action == WifiAction::kProvision) {
        wm.StartConfigAp();
    } else if (!SsidManager::GetInstance().GetSsidList().empty()) {
        wm.StartStation();
    }
    ShowWifiPanel();
}

void PassportShell::LeaveWifi() {
    StopHttp();
    auto& wm = WifiManager::GetInstance();
    if (wm.IsInitialized()) {
        wm.StopStation();
        if (wm.IsConfigMode()) {
            wm.StopConfigAp();
        }
    }
    ShowMenu();
}

void PassportShell::PollWifi() {
    if (state_ != State::kWifi) {
        return;
    }
    auto& wm = WifiManager::GetInstance();
    bool want_http = wm.IsConnected() && wifi_action_ == WifiAction::kTransfer;
    if (want_http && !http_started_) {
        StartHttp();
    } else if (!want_http && http_started_) {
        StopHttp();
    }
    ShowWifiPanel();
}

void PassportShell::StartHttp() {
    if (http_started_) {
        return;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 6;
    cfg.lru_purge_enable = true;
    cfg.uri_match_fn = httpd_uri_match_wildcard;
    if (httpd_start(&g_http, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed");
        return;
    }
    httpd_uri_t root = {};
    root.uri = "/";
    root.method = HTTP_GET;
    root.handler = root_get;
    httpd_register_uri_handler(g_http, &root);
    httpd_uri_t up = {};
    up.uri = "/u/*";
    up.method = HTTP_POST;
    up.handler = upload_post;
    httpd_register_uri_handler(g_http, &up);
    httpd_uri_t ls = {};
    ls.uri = "/ls";
    ls.method = HTTP_GET;
    ls.handler = ls_get;
    httpd_register_uri_handler(g_http, &ls);
    httpd_uri_t img = {};
    img.uri = "/img/*";
    img.method = HTTP_GET;
    img.handler = img_get;
    httpd_register_uri_handler(g_http, &img);
    http_started_ = true;
    ESP_LOGI(TAG, "upload server started");
}

void PassportShell::StopHttp() {
    if (g_http != nullptr) {
        httpd_stop(g_http);
        g_http = nullptr;
    }
    http_started_ = false;
}

bool PassportShell::RunStartup() {
    events_ = xEventGroupCreate();

    lv_disp_ = lv_display_get_default();
    draw_done_ = xSemaphoreCreateBinary();
    if (panel_io_ != nullptr && draw_done_ != nullptr) {
        esp_lcd_panel_io_callbacks_t cbs = {};
        cbs.on_color_trans_done = ColorDoneCb;
        esp_lcd_panel_io_register_event_callbacks(panel_io_, &cbs, this);
    }

    esp_vfs_spiffs_conf_t conf = {};
    conf.base_path = BadgeDir();
    conf.partition_label = "badge";
    conf.max_files = 6;
    conf.format_if_mount_failed = true;
    esp_err_t err = esp_vfs_spiffs_register(&conf);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "badge fs mount failed: %s", esp_err_to_name(err));
    }

    BuildRoot();
    RefreshBatteryUi();
    ShowBadge();

    bool quit = false;
    int64_t last_battery_us = esp_timer_get_time();
    while (!quit) {
        EventBits_t bits = xEventGroupWaitBits(events_, kBitUp | kBitDown | kBitOk | kBitWifi,
                                               pdTRUE, pdFALSE, pdMS_TO_TICKS(15000));
        // Also runs on every key/wifi event, but only reads the gauge when the
        // interval has elapsed.
        int64_t now_us = esp_timer_get_time();
        if (now_us - last_battery_us >= 15LL * 1000 * 1000) {
            last_battery_us = now_us;
            // While a badge frame is on screen the pill only exists inside the
            // composites, so the frame has to be redrawn to show a new level.
            if (RefreshBatteryUi() && state_ == State::kBadge) {
                ShowBadge();
            }
        }
        if (bits == 0) {
            continue;
        }
        if (bits & kBitWifi) {
            PollWifi();
        }
        if (bits & kBitUp) {
            if (state_ == State::kBadge && badge_count_ > 0) {
                badge_index_ = (badge_index_ + badge_count_ - 1) % badge_count_;
                ShowBadge();
            } else if (state_ == State::kMenu) {
                menu_index_ = (menu_index_ + 3) % 4;
                ShowMenu();
            }
        }
        if (bits & kBitDown) {
            if (state_ == State::kBadge && badge_count_ > 0) {
                badge_index_ = (badge_index_ + 1) % badge_count_;
                ShowBadge();
            } else if (state_ == State::kMenu) {
                menu_index_ = (menu_index_ + 1) % 4;
                ShowMenu();
            }
        }
        if (bits & kBitOk) {
            if (state_ == State::kBadge) {
                ShowMenu();
            } else if (state_ == State::kWifi) {
                LeaveWifi();
            } else if (state_ == State::kMenu) {
                if (menu_index_ == 0) {
                    ShowBadge();
                } else if (menu_index_ == 1) {
                    EnterWifi(WifiAction::kTransfer);
                } else if (menu_index_ == 2) {
                    EnterWifi(WifiAction::kProvision);
                } else {
                    quit = true;
                }
            }
        }
    }

    {
        DisplayLockGuard lock(display_);
        if (root_ != nullptr) {
            lv_obj_del(root_);
            root_ = nullptr;
            overlay_ = nullptr;
            battery_ = nullptr;
            battery_icon_ = nullptr;
        }
        if (chip_snap_ != nullptr) {
            lv_draw_buf_destroy(chip_snap_);
            chip_snap_ = nullptr;
        }
    }
    StopHttp();
    auto& wm = WifiManager::GetInstance();
    if (wm.IsInitialized()) {
        wm.StopStation();
        if (wm.IsConfigMode()) {
            wm.StopConfigAp();
        }
    }
    esp_vfs_spiffs_unregister("badge");
    return true;
}
