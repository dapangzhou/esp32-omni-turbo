#pragma once
/**
 * buttons_gpio.h — 纯 ESP-IDF 4 路物理按键状态机 + GPIO18 LEDC PWM 外接灯 + 安全 GPIO/ADC
 */

#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <string>
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_adc/adc_oneshot.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hw_config.h"

struct ButtonEvent {
  uint32_t tsMs;
  const char* name;
  const char* action;
  int extraMs;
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
    if (!mtx_) mtx_ = xSemaphoreCreateMutex();
    uint64_t mask = 0;
    for (int i = 0; i < kNumBtns; i++) mask |= (1ULL << btns[i].pin);
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = mask;
    cfg.mode = GPIO_MODE_INPUT;
    cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&cfg);
  }

  bool isPressed(const char* name, uint32_t* holdMs = nullptr) const {
    for (int i = 0; i < kNumBtns; i++) {
      if (strcmp(btns[i].name, name) == 0) {
        if (holdMs) *holdMs = btns[i].pressed ? (omni_millis() - btns[i].downMs) : 0;
        return btns[i].pressed;
      }
    }
    return false;
  }

  void suppressCurrentPress(const char* name) {
    for (int i = 0; i < kNumBtns; i++) {
      if (strcmp(btns[i].name, name) == 0) {
        btns[i].suppressRelease = true;
        btns[i].longFired = true;
        btns[i].clickCount = 0;
      }
    }
  }

  void enqueueCustom(const char* name, const char* action, int extraMs = 0) {
    ButtonEvent dummy;
    pushEvent(omni_millis(), name, action, extraMs, dummy);
  }

  bool poll(ButtonEvent& outEv) {
    uint32_t now = omni_millis();
    for (int i = 0; i < kNumBtns; i++) {
      auto& b = btns[i];
      bool rawDown = (gpio_get_level((gpio_num_t)b.pin) == 0);
      if (rawDown && !b.pressed) {
        if (now - b.upMs > 35) {
          b.pressed = true; b.downMs = now;
          b.longFired = false; b.veryLongFired = false; b.suppressRelease = false;
        }
      } else if (rawDown && b.pressed) {
        uint32_t held = now - b.downMs;
        if (!b.longFired && !b.suppressRelease && held >= 800) {
          b.longFired = true; b.clickCount = 0;
          pushEvent(now, b.name, "long_press", (int)held, outEv);
          return true;
        }
        if (!b.veryLongFired && !b.suppressRelease && held >= 3000) {
          b.veryLongFired = true; b.clickCount = 0;
          pushEvent(now, b.name, "very_long_press", (int)held, outEv);
          return true;
        }
      } else if (!rawDown && b.pressed) {
        if (now - b.downMs > 35) {
          b.pressed = false; b.upMs = now;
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

  std::string eventsJson(bool clearAfter = false) {
    if (mtx_) xSemaphoreTake(mtx_, portMAX_DELAY);
    std::string out = "[";
    for (int i = 0; i < qCount_; i++) {
      int idx = (qHead_ + i) % kQueueCap;
      if (i > 0) out += ",";
      out += "{\"ts_ms\":" + std::to_string(queue_[idx].tsMs)
           + ",\"button\":\"" + queue_[idx].name
           + "\",\"action\":\"" + queue_[idx].action + "\"";
      if (queue_[idx].extraMs > 0) {
        out += ",\"duration_ms\":" + std::to_string(queue_[idx].extraMs);
      }
      out += "}";
    }
    out += "]";
    if (clearAfter) { qHead_ = 0; qCount_ = 0; }
    if (mtx_) xSemaphoreGive(mtx_);
    return out;
  }

 private:
  SemaphoreHandle_t mtx_ = nullptr;
  ButtonEvent queue_[kQueueCap] = {};
  int qHead_ = 0;
  int qCount_ = 0;

  void pushEvent(uint32_t ts, const char* name, const char* action, int extraMs, ButtonEvent& outEv) {
    outEv = {ts, name, action, extraMs};
    if (mtx_) xSemaphoreTake(mtx_, portMAX_DELAY);
    int tail = (qHead_ + qCount_) % kQueueCap;
    queue_[tail] = outEv;
    if (qCount_ < kQueueCap) qCount_++;
    else qHead_ = (qHead_ + 1) % kQueueCap;
    if (mtx_) xSemaphoreGive(mtx_);
  }
};

class LampAndGpioController {
 public:
  bool lampOn = false;
  int lampDuty = 0;

  void begin() {
    ledc_timer_config_t tcfg = {};
    tcfg.speed_mode = LEDC_LOW_SPEED_MODE;
    tcfg.duty_resolution = LEDC_TIMER_8_BIT;
    tcfg.timer_num = LEDC_TIMER_0;
    tcfg.freq_hz = 5000;
    tcfg.clk_cfg = LEDC_AUTO_CLK;
    ledc_timer_config(&tcfg);

    ledc_channel_config_t ccfg = {};
    ccfg.gpio_num = PIN_LAMP_GPIO;
    ccfg.speed_mode = LEDC_LOW_SPEED_MODE;
    ccfg.channel = LEDC_CHANNEL_0;
    ccfg.timer_sel = LEDC_TIMER_0;
    ccfg.duty = 0;
    ccfg.hpoint = 0;
    ledc_channel_config(&ccfg);

    adc_oneshot_unit_init_cfg_t ucfg = {};
    ucfg.unit_id = ADC_UNIT_1;
    adc_oneshot_new_unit(&ucfg, &adc1_);
    setLamp(false, 0);
  }

  void setLamp(bool on, int duty = -1) {
    lampOn = on;
    lampDuty = on ? (duty >= 0 ? std::max(1, std::min(255, duty)) : 255) : 0;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, lampDuty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
  }

  int readAdcMv(int pin) {
    if (!adc1_ || pin < 1 || pin > 10) return -1;
    adc_channel_t ch = (adc_channel_t)(pin - 1); // ESP32-S3 GPIO1..10 -> ADC1_CH0..9
    adc_oneshot_chan_cfg_t ccfg = {};
    ccfg.atten = ADC_ATTEN_DB_12;
    ccfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    adc_oneshot_config_channel(adc1_, ch, &ccfg);
    int raw = 0;
    if (adc_oneshot_read(adc1_, ch, &raw) != ESP_OK) return -1;
    return (raw * 3300) / 4095;
  }

 private:
  adc_oneshot_unit_handle_t adc1_ = nullptr;
};
