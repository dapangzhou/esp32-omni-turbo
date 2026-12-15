#pragma once
/**
 * hw_config.h — ESP32-S3-N16R8 全硬件合体固件引脚与运行参数配置（v1.1.0-omni）
 *
 * 引脚默认严格对齐原厂备份（xiaozhi v1.9.4 / bread-compact-wifi），
 * 支持双槽无线 OTA、多 Wi-Fi 记忆与 SoftAP 网页配网、PTT 按住说话、自动防烧屏与 NTP 时钟。
 */

#include <Arduino.h>

#define OMNI_FW_VERSION       "1.2.0-omni"
#define OMNI_MDNS_NAME        "esp32-omni"
#define OMNI_BLE_NAME         "ESP32-Omni-HID"
#define OMNI_AP_SSID          "ESP32-Omni-Setup"
#define OMNI_MAX_WIFI         5

// 默认防烧屏休眠时间（秒；0 表示关闭）
#define OLED_DEFAULT_DIM_SEC   60
#define OLED_DEFAULT_SLEEP_SEC 180

// 1. I2C OLED (SSD1306 128x32 — 原厂备份反汇编实锤 128x32)
#define PIN_OLED_SDA     41
#define PIN_OLED_SCL     42
#define OLED_DEFAULT_W   128
#define OLED_DEFAULT_H   32

// 2. I2S 音频（Simplex 默认：INMP441 麦 + MAX98357A 功放；Duplex 共用 WS=4/BCLK=5）
#define PIN_MIC_WS       4
#define PIN_MIC_SCK      5
#define PIN_MIC_DIN      6

#define PIN_SPK_DOUT     7
#define PIN_SPK_BCLK     15
#define PIN_SPK_LRCK     16

#define AUDIO_SAMPLE_RATE 16000

// 3. 板载 WS2812 RGB 灯（RMT 硬件驱动）
#define PIN_RGB_LED      48

// 4. 4 路物理按键（低电平按下，内部上拉）
#define PIN_BTN_BOOT     0
#define PIN_BTN_TOUCH    47
#define PIN_BTN_VOL_UP   40
#define PIN_BTN_VOL_DOWN 39

// 5. 外接可控灯 / 继电器（支持数字开关与 PWM 调光）
#define PIN_LAMP_GPIO    18

// 6. 可选电池 ADC 采样引脚（安全白名单内，默认 GPIO1）
#define PIN_BAT_ADC      1

// 7. 严禁操作的芯片保留引脚判断（GPIO26–37 为 Flash/OPI PSRAM，GPIO43–44 为 UART0）
inline bool isSafeUserGPIO(int pin) {
  if (pin < 0 || pin > 48) return false;
  if (pin >= 26 && pin <= 37) return false; // Flash / Octal PSRAM
  if (pin == 43 || pin == 44) return false; // UART0 TX/RX
  if (pin == 19 || pin == 20) return false; // USB D-/D+
  return true;
}
