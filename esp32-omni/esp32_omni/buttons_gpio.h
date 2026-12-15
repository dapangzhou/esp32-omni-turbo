#pragma once
/**
 * buttons_gpio.h — 4 路物理按键状态机（支持单击/双击/长按/超长按/按住说话 PTT）
 *                  + 外接灯 PWM 控制 + 安全 GPIO/ADC + I2C 总线扫描
 */

#include <Arduino.h>
#include <Wire.h>
#include "hw_config.h"

struct ButtonEvent {
  uint32_t tsMs;
  const char* name;
  const char* action; // "click" | "double_click" | "long_press" | "very_long_press" | "ptt_ready"
  int extraMs;        // 可选附加时长（例如 PTT 录音时长 ms）
};

class ButtonManager {
 public:
  static constexpr int kNumBtns = 4;
  static constexpr int kQueueCap = 24;

  struct BtnState {
    const char* name;
    int pin;
    bool pressed;
    uint32_t downMs;
    uint32_t upMs;
    bool longFired;
    bool veryLongFired;
    bool suppressRelease;
    int clickCount;
  };

  BtnState btns[kNumBtns] = {
    {"boot",     PIN_BTN_BOOT,     false, 0, 0, false, false, false, 0},
    {"touch",    PIN_BTN_TOUCH,    false, 0, 0, false, false, false, 0},
    {"vol_up",   PIN_BTN_VOL_UP,   false, 0, 0, false, false, false, 0},
    {"vol_down", PIN_BTN_VOL_DOWN, false, 0, 0, false, false, false, 0},
  };

  void begin() {
    for (int i = 0; i < kNumBtns; i++) {
      pinMode(btns[i].pin, INPUT_PULLUP);
    }
  }

  // 查询某键当前是否正处于物理按下态（已消抖），并可返回已按住毫秒数
  bool isPressed(const char* name, uint32_t* holdMs = nullptr) const {
    for (int i = 0; i < kNumBtns; i++) {
      if (strcmp(btns[i].name, name) == 0) {
        if (holdMs) {
          *holdMs = btns[i].pressed ? (millis() - btns[i].downMs) : 0;
        }
        return btns[i].pressed;
      }
    }
    return false;
  }

  // 抑制某键本次松手后的单击/长按事件（供 TOUCH 按住说话 PTT 接管时使用）
  void suppressCurrentPress(const char* name) {
    for (int i = 0; i < kNumBtns; i++) {
      if (strcmp(btns[i].name, name) == 0) {
        btns[i].suppressRelease = true;
        btns[i].longFired = true;
        btns[i].clickCount = 0;
      }
    }
  }

  // 外部业务向事件队列压入自定义事件（例如 ptt_ready）
  void enqueueCustom(const char* name, const char* action, int extraMs = 0) {
    ButtonEvent dummy;
    pushEvent(millis(), name, action, extraMs, dummy);
  }

  // 非阻塞扫描，若有新事件产生返回 true 并填入 outEv
  bool poll(ButtonEvent& outEv) {
    uint32_t now = millis();
    for (int i = 0; i < kNumBtns; i++) {
      auto& b = btns[i];
      bool rawDown = (digitalRead(b.pin) == LOW);

      if (rawDown && !b.pressed) {
        if (now - b.upMs > 35) { // 硬件消抖
          b.pressed = true;
          b.downMs = now;
          b.longFired = false;
          b.veryLongFired = false;
          b.suppressRelease = false;
        }
      } else if (rawDown && b.pressed) {
        uint32_t held = now - b.downMs;
        if (!b.longFired && !b.suppressRelease && held >= 800) {
          b.longFired = true;
          b.clickCount = 0;
          pushEvent(now, b.name, "long_press", (int)held, outEv);
          return true;
        }
        if (!b.veryLongFired && !b.suppressRelease && held >= 3000) {
          b.veryLongFired = true;
          b.clickCount = 0;
          pushEvent(now, b.name, "very_long_press", (int)held, outEv);
          return true;
        }
      } else if (!rawDown && b.pressed) {
        if (now - b.downMs > 35) {
          b.pressed = false;
          b.upMs = now;
          if (!b.longFired && !b.suppressRelease) {
            b.clickCount++;
            if (b.clickCount >= 2) {
              b.clickCount = 0;
              pushEvent(now, b.name, "double_click", 0, outEv);
              return true;
            }
          }
          b.suppressRelease = false;
        }
      } else if (!rawDown && !b.pressed && b.clickCount == 1) {
        if (now - b.upMs >= 260) {
          b.clickCount = 0;
          pushEvent(now, b.name, "click", 0, outEv);
          return true;
        }
      }
    }
    return false;
  }

  String eventsJson(bool clearAfter = false) {
    String out = "[";
    for (int i = 0; i < qCount_; i++) {
      int idx = (qHead_ + i) % kQueueCap;
      if (i > 0) out += ",";
      out += "{\"ts_ms\":" + String(queue_[idx].tsMs)
           + ",\"button\":\"" + String(queue_[idx].name)
           + "\",\"action\":\"" + String(queue_[idx].action) + "\"";
      if (queue_[idx].extraMs > 0) {
        out += ",\"duration_ms\":" + String(queue_[idx].extraMs);
      }
      out += "}";
    }
    out += "]";
    if (clearAfter) {
      qHead_ = 0;
      qCount_ = 0;
    }
    return out;
  }

 private:
  ButtonEvent queue_[kQueueCap];
  int qHead_ = 0;
  int qCount_ = 0;

  void pushEvent(uint32_t ts, const char* name, const char* action, int extraMs, ButtonEvent& outEv) {
    outEv = {ts, name, action, extraMs};
    int tail = (qHead_ + qCount_) % kQueueCap;
    queue_[tail] = outEv;
    if (qCount_ < kQueueCap) {
      qCount_++;
    } else {
      qHead_ = (qHead_ + 1) % kQueueCap;
    }
  }
};

class LampAndGpioController {
 public:
  bool lampOn = false;
  int lampDuty = 0; // 0..255 (PWM)

  void begin() {
    // ESP32 Arduino 3.x 新版 LEDC API：支持 GPIO18 外接灯开关与 8-bit 5kHz PWM 调光
    ledcAttach(PIN_LAMP_GPIO, 5000, 8);
    setLamp(false, 0);
  }

  void setLamp(bool on, int duty = -1) {
    lampOn = on;
    if (!on) {
      lampDuty = 0;
    } else {
      lampDuty = (duty >= 0) ? constrain(duty, 1, 255) : 255;
    }
    ledcWrite(PIN_LAMP_GPIO, lampDuty);
  }

  // 扫描当前 I2C 总线上的所有外设地址，返回 JSON 数组字符串（如 ["0x3c"]）
  String scanI2cJson() {
    String out = "[";
    bool first = true;
    for (uint8_t addr = 1; addr < 127; addr++) {
      Wire.beginTransmission(addr);
      if (Wire.endTransmission() == 0) {
        if (!first) out += ",";
        first = false;
        char buf[8];
        snprintf(buf, sizeof(buf), "\"0x%02x\"", addr);
        out += buf;
      }
    }
    out += "]";
    return out;
  }

  // 安全读取 ADC 毫伏值（仅允许安全引脚）
  int readAdcMv(int pin) {
    if (!isSafeUserGPIO(pin)) return -1;
    return analogReadMilliVolts(pin);
  }
};
