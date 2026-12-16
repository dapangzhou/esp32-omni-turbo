#pragma once
/**
 * rgb_led.h — 板载 WS2812 RGB 炫彩状态灯引擎（GPIO48，RMT 硬件时序）
 *
 * 支持模式：off / solid / breathe / rainbow / blink / vu（麦克风声控节奏灯）
 */

#include <Arduino.h>
#include <math.h>
#include "hw_config.h"

class RgbLedController {
 public:
  String mode = "breathe";
  uint8_t r = 0, g = 120, b = 255;
  uint8_t brightness = 36; // 默认柔和亮度，不刺眼
  uint32_t speedMs = 1800;

  void begin(int pin = PIN_RGB_LED) {
    pin_ = pin;
    applyColor(0, 0, 0);
    breatheStartMs_ = millis();
  }

  void set(const String& m, int nr, int ng, int nb, int bri = -1, int spd = -1) {
    if (m.length() > 0) mode = m;
    if (nr >= 0) r = constrain(nr, 0, 255);
    if (ng >= 0) g = constrain(ng, 0, 255);
    if (nb >= 0) b = constrain(nb, 0, 255);
    if (bri >= 0) brightness = constrain(bri, 0, 255);
    if (spd >= 100) speedMs = (uint32_t)spd;
    if (mode == "off") {
      applyColor(0, 0, 0);
    } else if (mode == "solid") {
      applyScaled(r, g, b, brightness);
    }
    if (mode == "breathe") breatheStartMs_ = millis();
  }

  // 非阻塞循环更新（支持传入当前麦克风电平 0.0~1.0 用于 vu 声控灯效）
  void tick(float micLevel = 0.0f) {
    uint32_t now = millis();
    if (now - lastTick_ < 15) return;
    lastTick_ = now;

    if (mode == "off") {
      return;
    } else if (mode == "solid") {
      applyScaled(r, g, b, brightness);
    } else if (mode == "breathe") {
      uint32_t cycle = max<uint32_t>(120, speedMs);
      float phase = (float)((now - breatheStartMs_) % cycle) / (float)cycle * 2.0f * (float)M_PI;
      // 余弦呼吸：起点/终点导数为零，从暗平滑升起再回落，模式切换无亮度跳变
      float factor = (1.0f - cosf(phase)) * 0.5f;
      // Gamma 感知校正（γ≈2.2 的二次近似）：低亮段更细腻，更贴合人眼呼吸观感
      float perceptual = 0.06f + 0.94f * factor;
      uint8_t br = (uint8_t)lroundf((float)brightness * perceptual * perceptual);
      applyScaled(r, g, b, br);
    } else if (mode == "blink") {
      bool on = ((now / max<uint32_t>(120, speedMs / 2)) % 2) == 0;
      if (on) applyScaled(r, g, b, brightness);
      else applyColor(0, 0, 0);
    } else if (mode == "rainbow") {
      uint8_t hue = (uint8_t)((now / max<uint32_t>(8, speedMs / 256)) & 0xFF);
      uint8_t rr, gg, bb;
      hsvToRgb(hue, rr, gg, bb);
      applyScaled(rr, gg, bb, brightness);
    } else if (mode == "vu") {
      float lvl = constrain(micLevel, 0.0f, 1.0f);
      // 绿 -> 黄 -> 红 随音量平滑过渡
      uint8_t rr = (uint8_t)(lvl * 255.0f);
      uint8_t gg = (uint8_t)((1.0f - lvl * 0.7f) * 255.0f);
      uint8_t bb = (uint8_t)((1.0f - lvl) * 80.0f);
      uint8_t br = (uint8_t)(max(8.0f, lvl * (float)brightness * 1.8f));
      applyScaled(rr, gg, bb, min<int>(255, br));
    }
  }

  void flashTest() {
    applyScaled(255, 0, 0, 50); delay(180);
    applyScaled(0, 255, 0, 50); delay(180);
    applyScaled(0, 0, 255, 50); delay(180);
    applyScaled(r, g, b, brightness);
  }

 private:
  int pin_ = PIN_RGB_LED;
  uint32_t lastTick_ = 0;
  uint32_t breatheStartMs_ = 0;
  uint8_t lastOutR_ = 0, lastOutG_ = 0, lastOutB_ = 0;
  bool lastOutValid_ = false;

  void applyScaled(uint8_t cr, uint8_t cg, uint8_t cb, uint8_t bri) {
    uint8_t sr = (uint8_t)((uint16_t)cr * bri / 255);
    uint8_t sg = (uint8_t)((uint16_t)cg * bri / 255);
    uint8_t sb = (uint8_t)((uint16_t)cb * bri / 255);
    applyColor(sr, sg, sb);
  }

  void applyColor(uint8_t cr, uint8_t cg, uint8_t cb) {
    if (lastOutValid_ && cr == lastOutR_ && cg == lastOutG_ && cb == lastOutB_) return;
    lastOutR_ = cr; lastOutG_ = cg; lastOutB_ = cb; lastOutValid_ = true;
    rgbLedWrite(pin_, cr, cg, cb);
  }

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
