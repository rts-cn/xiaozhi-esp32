// Optional debug helper: mirror ESP_LOG output to a USB CDC-ACM device.
//
// Enabled by CONFIG_USB_CDC_LOG (see Kconfig and README.md). TinyUSB is
// started from a dedicated task after a short delay so that a problem in the
// USB stack cannot block the application startup, and log formatting uses a
// static buffer plus a non-blocking mutex so logging from small-stack tasks
// neither overflows the stack nor blocks.

#include "sdkconfig.h"

#if CONFIG_USB_CDC_LOG

#if !CONFIG_TINYUSB_CDC_ENABLED
#error "CONFIG_USB_CDC_LOG requires CONFIG_TINYUSB_CDC_ENABLED (Component config -> TinyUSB -> Enable TinyUSB CDC feature)"
#endif

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "tinyusb_cdc_acm.h"
#include "tinyusb_default_config.h"
#include "tusb.h"

#define TAG "usb_cdc_log"

#ifndef CONFIG_USB_CDC_LOG_DELAY_MS
#define CONFIG_USB_CDC_LOG_DELAY_MS 2000
#endif

static volatile bool s_ready = false;
static SemaphoreHandle_t s_lock = NULL;
static char s_buf[256];
static vprintf_like_t s_prev_vprintf = NULL;

static const tusb_desc_device_t s_device_desc = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = TINYUSB_ESPRESSIF_VID,
    .idProduct = 0x4002,
    .bcdDevice = 0x0100,
    .iManufacturer = 0x01,
    .iProduct = 0x02,
    .iSerialNumber = 0x03,
    .bNumConfigurations = 0x01,
};

#if (TUD_OPT_HIGH_SPEED)
static const tusb_desc_device_qualifier_t s_device_qualifier = {
    .bLength = sizeof(tusb_desc_device_qualifier_t),
    .bDescriptorType = TUSB_DESC_DEVICE_QUALIFIER,
    .bcdUSB = 0x0200,
    .bDeviceClass = TUSB_CLASS_MISC,
    .bDeviceSubClass = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .bNumConfigurations = 0x01,
    .bReserved = 0,
};
#endif

static const uint8_t s_config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, (TUD_CONFIG_DESC_LEN + TUD_CDC_DESC_LEN),
                          TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_CDC_DESCRIPTOR(0, 4, 0x81, 8, 0x02, 0x82, (TUD_OPT_HIGH_SPEED ? 512 : 64)),
};

static void cdc_write(const char *buf, size_t len)
{
    size_t off = 0;
    while (off < len) {
        size_t chunk = len - off;
        if (chunk > 256) {
            chunk = 256;
        }
        tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, (const uint8_t *)buf + off, chunk);
        tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
        off += chunk;
    }
}

static int cdc_vprintf(const char *fmt, va_list ap)
{
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int ret = s_prev_vprintf ? s_prev_vprintf(fmt, ap) : 0;

    if (s_ready && s_lock != NULL && xSemaphoreTake(s_lock, 0) == pdTRUE) {
        int len = vsnprintf(s_buf, sizeof(s_buf), fmt, ap_copy);
        if (len > 0) {
            size_t n = (size_t)len < sizeof(s_buf) ? (size_t)len : sizeof(s_buf) - 1;
            cdc_write(s_buf, n);
        }
        xSemaphoreGive(s_lock);
    }
    va_end(ap_copy);
    return ret;
}

static void usb_cdc_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(CONFIG_USB_CDC_LOG_DELAY_MS));

    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        vTaskDelete(NULL);
        return;
    }

    tinyusb_config_t tusb_cfg = TINYUSB_DEFAULT_CONFIG();
    tusb_cfg.descriptor.device = &s_device_desc;
    tusb_cfg.descriptor.full_speed_config = s_config_desc;
#if (TUD_OPT_HIGH_SPEED)
    tusb_cfg.descriptor.qualifier = &s_device_qualifier;
    tusb_cfg.descriptor.high_speed_config = s_config_desc;
#endif

    esp_err_t ret = tinyusb_driver_install(&tusb_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "tinyusb_driver_install failed: 0x%x", ret);
        vTaskDelete(NULL);
        return;
    }

    tinyusb_config_cdcacm_t acm_cfg = {
        .cdc_port = TINYUSB_CDC_ACM_0,
        .callback_rx = NULL,
        .callback_rx_wanted_char = NULL,
        .callback_line_state_changed = NULL,
        .callback_line_coding_changed = NULL,
    };
    ret = tinyusb_cdcacm_init(&acm_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "tinyusb_cdcacm_init failed: 0x%x", ret);
        vTaskDelete(NULL);
        return;
    }

    s_prev_vprintf = esp_log_set_vprintf(cdc_vprintf);
    s_ready = true;
    ESP_LOGI(TAG, "USB CDC log enabled");
    vTaskDelete(NULL);
}

__attribute__((constructor)) static void usb_cdc_log_start(void)
{
    xTaskCreate(usb_cdc_task, "usb_cdc_log", 4096, NULL, 4, NULL);
}

#endif  // CONFIG_USB_CDC_LOG
