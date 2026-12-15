#pragma once
/**
 * hw_config.h — ESP32-Omni-IDF (ESP-IDF v5.5 原生全栈固件) 硬件引脚与全局参数
 *
 * 严格对齐 ESP32-S3-N16R8（16 MB QIO Flash + 8 MB OPI PSRAM）板载硬件：
 * - OLED SSD1306 128x32: SDA=41, SCL=42 (0x3C)
 * - I2S 音频 Simplex: INMP441 (WS=4, SCK=5, DIN=6) + MAX98357A (DOUT=7, BCLK=15, LRCK=16)
 * - WS2812 RGB: GPIO48 (RMT)
 * - 4 路物理按键: BOOT=0, TOUCH=47, VOL+=40, VOL-=39
 * - 外接可控灯: GPIO18 (LEDC PWM)
 */

#include <stdint.h>
#include <stdbool.h>
#include "esp_timer.h"

#define OMNI_FW_VERSION        "2.1.0-idf"
#define OMNI_MDNS_NAME         "esp32-omni"
#define OMNI_BLE_NAME          "ESP32-Omni-HID"
#define OMNI_AP_SSID           "ESP32-Omni-Setup"
#define OMNI_MAX_WIFI          5

#define OLED_DEFAULT_DIM_SEC   60
#define OLED_DEFAULT_SLEEP_SEC 180

#define PIN_OLED_SDA           41
#define PIN_OLED_SCL           42
#define OLED_DEFAULT_W         128
#define OLED_DEFAULT_H         32

#define PIN_MIC_WS             4
#define PIN_MIC_SCK            5
#define PIN_MIC_DIN            6

#define PIN_SPK_DOUT           7
#define PIN_SPK_BCLK           15
#define PIN_SPK_LRCK           16

#define AUDIO_SAMPLE_RATE      16000

#define PIN_RGB_LED            48

#define PIN_BTN_BOOT           0
#define PIN_BTN_TOUCH          47
#define PIN_BTN_VOL_UP         40
#define PIN_BTN_VOL_DOWN       39

#define PIN_LAMP_GPIO          18
#define PIN_BAT_ADC            1

inline uint32_t omni_millis() {
  return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

inline bool isSafeUserGPIO(int pin) {
  if (pin < 0 || pin > 48) return false;
  if (pin >= 26 && pin <= 37) return false; // Flash / Octal PSRAM
  if (pin == 43 || pin == 44) return false; // UART0 TX/RX
  if (pin == 19 || pin == 20) return false; // USB D-/D+
  return true;
}
