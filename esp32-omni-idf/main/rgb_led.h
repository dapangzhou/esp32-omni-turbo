#pragma once
/**
 * rgb_led.h — 纯 ESP-IDF espressif/led_strip (RMT) WS2812 RGB 炫彩状态灯引擎（GPIO48）
 * 支持模式：off / solid / breathe / rainbow / blink / vu（麦克风声控节奏灯）
 */

#include <stdint.h>
#include <math.h>
#include <algorithm>
#include <string>
#include "led_strip.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hw_config.h"

class RgbLedController {
 public:
  std::string mode = "breathe";
  uint8_t r = 0, g = 180, b = 255;
  uint8_t brightness = 36;
  uint32_t speedMs = 1800;

  void begin(int pin = PIN_RGB_LED) {
    led_strip_config_t stripCfg = {};
    stripCfg.strip_gpio_num = pin;
    stripCfg.max_leds = 1;
    stripCfg.led_model = LED_MODEL_WS2812;
    stripCfg.color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB;

    led_strip_rmt_config_t rmtCfg = {};
    rmtCfg.clk_src = RMT_CLK_SRC_DEFAULT;
    rmtCfg.resolution_hz = 10 * 1000 * 1000;
    if (led_strip_new_rmt_device(&stripCfg, &rmtCfg, &strip_) == ESP_OK) {
      applyColor(0, 0, 0);
    }
    breatheStartMs_ = omni_millis();
  }

  void set(const std::string& m, int nr = -1, int ng = -1, int nb = -1, int bri = -1, int spd = -1) {
    if (!m.empty()) mode = m;
    if (nr >= 0) r = (uint8_t)std::max(0, std::min(255, nr));
    if (ng >= 0) g = (uint8_t)std::max(0, std::min(255, ng));
    if (nb >= 0) b = (uint8_t)std::max(0, std::min(255, nb));
    if (bri >= 0) brightness = (uint8_t)std::max(0, std::min(255, bri));
    if (spd >= 100) speedMs = (uint32_t)spd;
    if (mode == "off") applyColor(0, 0, 0);
    else if (mode == "solid") applyScaled(r, g, b, brightness);
    if (mode == "breathe") breatheStartMs_ = omni_millis();
  }

  void tick(float micLevel = 0.0f) {
    uint32_t now = omni_millis();
    if (now - lastTick_ < 15) return;
    lastTick_ = now;
    if (mode == "off") return;
    if (mode == "solid") {
      applyScaled(r, g, b, brightness);
    } else if (mode == "breathe") {
      uint32_t cycle = std::max<uint32_t>(120, speedMs);
      float phase = (float)((now - breatheStartMs_) % cycle) / (float)cycle * 2.0f * (float)M_PI;
      // 余弦呼吸：起点/终点导数为零，从暗平滑升起再回落，模式切换无亮度跳变
      float factor = (1.0f - cosf(phase)) * 0.5f;
      // Gamma 感知校正（γ≈2.2 的二次近似）：低亮段更细腻，更贴合人眼呼吸观感
      float perceptual = 0.06f + 0.94f * factor;
      uint8_t br = (uint8_t)lroundf((float)brightness * perceptual * perceptual);
      applyScaled(r, g, b, br);
    } else if (mode == "blink") {
      bool on = ((now / std::max<uint32_t>(120, speedMs / 2)) % 2) == 0;
      if (on) applyScaled(r, g, b, brightness);
      else applyColor(0, 0, 0);
    } else if (mode == "rainbow") {
      uint8_t hue = (uint8_t)((now / std::max<uint32_t>(8, speedMs / 256)) & 0xFF);
      uint8_t rr, gg, bb;
      hsvToRgb(hue, rr, gg, bb);
      applyScaled(rr, gg, bb, brightness);
    } else if (mode == "vu") {
      float lvl = std::max(0.0f, std::min(1.0f, micLevel));
      uint8_t rr = (uint8_t)(lvl * 255.0f);
      uint8_t gg = (uint8_t)((1.0f - lvl * 0.7f) * 255.0f);
      uint8_t bb = (uint8_t)((1.0f - lvl) * 80.0f);
      uint8_t br = (uint8_t)std::min(255.0f, std::max(8.0f, lvl * (float)brightness * 1.8f));
      applyScaled(rr, gg, bb, br);
    }
  }

  void flashTest() {
    applyScaled(255, 0, 0, 50); vTaskDelay(pdMS_TO_TICKS(160));
    applyScaled(0, 255, 0, 50); vTaskDelay(pdMS_TO_TICKS(160));
    applyScaled(0, 0, 255, 50); vTaskDelay(pdMS_TO_TICKS(160));
    applyScaled(r, g, b, brightness);
  }

 private:
  led_strip_handle_t strip_ = nullptr;
  uint32_t lastTick_ = 0;
  uint32_t breatheStartMs_ = 0;

  void applyScaled(uint8_t cr, uint8_t cg, uint8_t cb, uint8_t bri) {
    applyColor((uint8_t)((uint16_t)cr * bri / 255),
               (uint8_t)((uint16_t)cg * bri / 255),
               (uint8_t)((uint16_t)cb * bri / 255));
  }

  void applyColor(uint8_t cr, uint8_t cg, uint8_t cb) {
    if (!strip_) return;
    if (lastOutValid_ && cr == lastOutR_ && cg == lastOutG_ && cb == lastOutB_) return;
    lastOutR_ = cr; lastOutG_ = cg; lastOutB_ = cb; lastOutValid_ = true;
    led_strip_set_pixel(strip_, 0, cr, cg, cb);
    led_strip_refresh(strip_);
  }

  uint8_t lastOutR_ = 0, lastOutG_ = 0, lastOutB_ = 0;
  bool lastOutValid_ = false;

  static void hsvToRgb(uint8_t h, uint8_t& rr, uint8_t& gg, uint8_t& bb) {
    uint8_t region = h / 43;
    uint8_t rem = (h - (region * 43)) * 6;
    switch (region) {
      case 0: rr = 255; gg = rem; bb = 0; break;
      case 1: rr = 255 - rem; gg = 255; bb = 0; break;
      case 2: rr = 0; gg = 255; bb = rem; break;
      case 3: rr = 0; gg = 255 - rem; bb = 255; break;
      case 4: rr = rem; gg = 0; bb = 255; break;
      default: rr = 255; gg = 0; bb = 255 - rem; break;
    }
  }
};
