#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>
#include <esp_adc/adc_oneshot.h>

// Yixing Y2 / Cherry-Y2 (ESP32-S3, 16MB Flash, 8MB PSRAM)

// Full-duplex I2S uses one shared BCLK/WS clock, so RX and TX run at the
// same physical rate (24 kHz). AudioService resamples input down to 16 kHz
// for the wake word engine.
#define AUDIO_INPUT_SAMPLE_RATE  24000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

#define AUDIO_I2S_GPIO_WS   GPIO_NUM_3
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_4
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_5
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_6

#define TOUCH_I2C_SDA_PIN GPIO_NUM_1
#define TOUCH_I2C_SCL_PIN GPIO_NUM_2

// ST7789 and FT6336 share the same active-low reset.
#define BOARD_SHARE_RST_PIN GPIO_NUM_7
#define DISPLAY_SPI_MOSI_PIN GPIO_NUM_8
#define DISPLAY_SPI_SCLK_PIN GPIO_NUM_9
#define DISPLAY_SPI_CS_PIN   GPIO_NUM_10
#define DISPLAY_DC_PIN       GPIO_NUM_11
#define DISPLAY_BACKLIGHT_PIN GPIO_NUM_12
#define DISPLAY_BACKLIGHT_OUTPUT_INVERT false

#define DISPLAY_WIDTH   240
#define DISPLAY_HEIGHT  320
#define DISPLAY_SWAP_XY  false
#define DISPLAY_MIRROR_X false
#define DISPLAY_MIRROR_Y false
#define DISPLAY_OFFSET_X 0
#define DISPLAY_OFFSET_Y 0

#define TOUCH_INT_PIN GPIO_NUM_13
#define TOUCH_RST_PIN GPIO_NUM_NC
#define TOUCH_SWAP_XY  false
#define TOUCH_MIRROR_X false
#define TOUCH_MIRROR_Y false

#define ML307_TX_PIN GPIO_NUM_15
#define ML307_RX_PIN GPIO_NUM_16

#define BATTERY_ADC_UNIT    ADC_UNIT_2
#define BATTERY_ADC_CHANNEL ADC_CHANNEL_6
#define BATTERY_ADC_ATTEN   ADC_ATTEN_DB_12

#define POWER_EN_PIN      GPIO_NUM_18
#define BOOT_BUTTON_GPIO  GPIO_NUM_0
#define POWER_BUTTON_GPIO GPIO_NUM_21

// PCA9557PW 8-bit I/O expander on the shared I2C bus.
#define PCA9557_I2C_ADDR      0x19
#define PCA9557_REG_INPUT     0x00
#define PCA9557_REG_OUTPUT    0x01
#define PCA9557_REG_POLARITY  0x02
#define PCA9557_REG_CONFIG    0x03
#define PCA9557_DIRECTION_CFG 0xDE  // P5 output, the rest inputs

#define PCA9557_PIN_TALK      1
#define PCA9557_PIN_VOL_DOWN  2
#define PCA9557_PIN_VOL_UP    3
#define PCA9557_PIN_CHARGING  4
#define PCA9557_PIN_ML307_EN  5
#define PCA9557_PIN_HEADPHONE 6
#define PCA9557_PIN_SD_DETECT 7

// SDMMC 4-bit TF card slot.
#define SD_CLK_PIN GPIO_NUM_38
#define SD_CMD_PIN GPIO_NUM_39
#define SD_D0_PIN  GPIO_NUM_40
#define SD_D1_PIN  GPIO_NUM_41
#define SD_D2_PIN  GPIO_NUM_48
#define SD_D3_PIN  GPIO_NUM_47

#endif  // _BOARD_CONFIG_H_
