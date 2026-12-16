#pragma once
/**
 * hw_config.h — ESP32-Omni-IDF (ESP-IDF v5.5 原生全栈固件) 硬件引脚与全局参数
 *
 * 公共引脚定义来自 ../../shared/hw_config_common.h；同硬件另见 esp32-omni/。
 */

#include <stdint.h>
#include <stdbool.h>
#include "esp_timer.h"
#include "../../shared/hw_config_common.h"

#define OMNI_FW_VERSION        "2.2.0-idf"

inline uint32_t omni_millis() {
  return (uint32_t)(esp_timer_get_time() / 1000ULL);
}
