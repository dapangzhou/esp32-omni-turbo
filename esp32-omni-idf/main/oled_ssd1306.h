#pragma once
/**
 * oled_ssd1306.h — 纯 ESP-IDF v5.5 I2C Master SSD1306 驱动（简体中文 + 23 表情 + 跑马灯 + 图形仪表盘）
 * 线程安全（带 FreeRTOS 互斥锁），支持 AI 任务、音频任务与 HTTP 服务器并发更新画面。
 */

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <algorithm>
#include <string>
#include "driver/i2c_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hw_config.h"
#include "font_zh12.h"
#include "oled_emojis.h"

static const uint8_t FONT5X7[][5] = {
  {0x00,0x00,0x00,0x00,0x00}, {0x00,0x00,0x5F,0x00,0x00}, {0x00,0x07,0x00,0x07,0x00}, {0x14,0x7F,0x14,0x7F,0x14},
  {0x24,0x2A,0x7F,0x2A,0x12}, {0x23,0x13,0x08,0x64,0x62}, {0x36,0x49,0x55,0x22,0x50}, {0x00,0x05,0x03,0x00,0x00},
  {0x00,0x1C,0x22,0x41,0x00}, {0x00,0x41,0x22,0x1C,0x00}, {0x14,0x08,0x3E,0x08,0x14}, {0x08,0x08,0x3E,0x08,0x08},
  {0x00,0x50,0x30,0x00,0x00}, {0x08,0x08,0x08,0x08,0x08}, {0x00,0x60,0x60,0x00,0x00}, {0x20,0x10,0x08,0x04,0x02},
  {0x3E,0x51,0x49,0x45,0x3E}, {0x00,0x42,0x7F,0x40,0x00}, {0x42,0x61,0x51,0x49,0x46}, {0x21,0x41,0x45,0x4B,0x31},
  {0x18,0x14,0x12,0x7F,0x10}, {0x27,0x45,0x45,0x45,0x39}, {0x3C,0x4A,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03},
  {0x36,0x49,0x49,0x49,0x36}, {0x06,0x49,0x49,0x29,0x1E}, {0x00,0x36,0x36,0x00,0x00}, {0x00,0x56,0x36,0x00,0x00},
  {0x08,0x14,0x22,0x41,0x00}, {0x14,0x14,0x14,0x14,0x14}, {0x00,0x41,0x22,0x14,0x08}, {0x02,0x01,0x51,0x09,0x06},
  {0x32,0x49,0x79,0x41,0x3E}, {0x7E,0x11,0x11,0x11,0x7E}, {0x7F,0x49,0x49,0x49,0x36}, {0x3E,0x41,0x41,0x41,0x22},
  {0x7F,0x41,0x41,0x22,0x1C}, {0x7F,0x49,0x49,0x49,0x41}, {0x7F,0x09,0x09,0x09,0x01}, {0x3E,0x41,0x49,0x49,0x7A},
  {0x7F,0x08,0x08,0x08,0x7F}, {0x00,0x41,0x7F,0x41,0x00}, {0x20,0x40,0x41,0x3F,0x01}, {0x7F,0x08,0x14,0x22,0x41},
  {0x7F,0x40,0x40,0x40,0x40}, {0x7F,0x02,0x0C,0x02,0x7F}, {0x7F,0x04,0x08,0x10,0x7F}, {0x3E,0x41,0x41,0x41,0x3E},
  {0x7F,0x09,0x09,0x09,0x06}, {0x3E,0x41,0x51,0x21,0x5E}, {0x7F,0x09,0x19,0x29,0x46}, {0x46,0x49,0x49,0x49,0x31},
  {0x01,0x01,0x7F,0x01,0x01}, {0x3F,0x40,0x40,0x40,0x3F}, {0x1F,0x20,0x40,0x20,0x1F}, {0x3F,0x40,0x38,0x40,0x3F},
  {0x63,0x14,0x08,0x14,0x63}, {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43}, {0x00,0x7F,0x41,0x41,0x00},
  {0x02,0x04,0x08,0x10,0x20}, {0x00,0x41,0x41,0x7F,0x00}, {0x04,0x02,0x01,0x02,0x04}, {0x40,0x40,0x40,0x40,0x40},
  {0x00,0x01,0x02,0x04,0x00}, {0x20,0x54,0x54,0x54,0x78}, {0x7F,0x48,0x44,0x44,0x38}, {0x38,0x44,0x44,0x44,0x20},
  {0x38,0x44,0x44,0x48,0x7F}, {0x38,0x54,0x54,0x54,0x18}, {0x08,0x7E,0x09,0x01,0x02}, {0x0C,0x52,0x52,0x52,0x3E},
  {0x7F,0x08,0x04,0x04,0x78}, {0x00,0x44,0x7D,0x40,0x00}, {0x20,0x40,0x44,0x3D,0x00}, {0x7F,0x10,0x28,0x44,0x00},
  {0x00,0x41,0x7F,0x40,0x00}, {0x7C,0x04,0x18,0x04,0x78}, {0x7C,0x08,0x04,0x04,0x78}, {0x38,0x44,0x44,0x44,0x38},
  {0x7C,0x14,0x14,0x14,0x08}, {0x08,0x14,0x14,0x18,0x7C}, {0x7C,0x08,0x04,0x04,0x08}, {0x48,0x54,0x54,0x54,0x20},
  {0x04,0x3F,0x44,0x40,0x20}, {0x3C,0x40,0x40,0x20,0x7C}, {0x1C,0x20,0x40,0x20,0x1C}, {0x3C,0x40,0x30,0x40,0x3C},
  {0x44,0x28,0x10,0x28,0x44}, {0x0C,0x50,0x50,0x50,0x3C}, {0x44,0x64,0x54,0x4C,0x44}, {0x00,0x08,0x36,0x41,0x00},
  {0x00,0x00,0x7F,0x00,0x00}, {0x00,0x41,0x36,0x08,0x00}, {0x08,0x08,0x2A,0x1C,0x08}
};

class OledSsd1306 {
 public:
  bool present = false;
  uint8_t i2cAddr = 0x3C;
  int width = OLED_DEFAULT_W;
  int height = OLED_DEFAULT_H;
  uint8_t contrast = 200;
  bool powerOn = true;
  bool inverted = false;
  bool mirrorX = true;
  bool mirrorY = true;
  bool dashboardMode = true;

  std::string currentEmotion = "neutral";
  bool showEmotionLayout = false;
  std::string viewTitle = "ESP32-OMNI";
  std::string viewBody = "";
  std::string viewSub = "";
  int viewProgress = -1;

  bool begin(int sda = PIN_OLED_SDA, int scl = PIN_OLED_SCL, int h = OLED_DEFAULT_H) {
    if (!mtx_) mtx_ = xSemaphoreCreateMutex();
    height = (h == 32) ? 32 : 64;

    i2c_master_bus_config_t busCfg = {};
    busCfg.i2c_port = I2C_NUM_0;
    busCfg.sda_io_num = (gpio_num_t)sda;
    busCfg.scl_io_num = (gpio_num_t)scl;
    busCfg.clk_source = I2C_CLK_SRC_DEFAULT;
    busCfg.glitch_ignore_cnt = 7;
    busCfg.flags.enable_internal_pullup = true;
    if (i2c_new_master_bus(&busCfg, &bus_) != ESP_OK) {
      present = false;
      return false;
    }

    if (i2c_master_probe(bus_, 0x3C, 50) == ESP_OK) {
      i2cAddr = 0x3C; present = true;
    } else if (i2c_master_probe(bus_, 0x3D, 50) == ESP_OK) {
      i2cAddr = 0x3D; present = true;
    } else {
      present = false;
      return false;
    }

    i2c_device_config_t devCfg = {};
    devCfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    devCfg.device_address = i2cAddr;
    devCfg.scl_speed_hz = 400000;
    if (i2c_master_bus_add_device(bus_, &devCfg, &dev_) != ESP_OK) {
      present = false;
      return false;
    }

    initPanel();
    clear();
    flush();
    return true;
  }

  // 扫描当前 I2C 总线上的全部外设地址（返回 JSON 数组）
  std::string scanI2cJson() {
    if (!bus_) return "[]";
    lock();
    std::string out = "[";
    bool first = true;
    for (uint8_t addr = 1; addr < 127; addr++) {
      if (i2c_master_probe(bus_, addr, 15) == ESP_OK) {
        if (!first) out += ",";
        first = false;
        char buf[12];
        snprintf(buf, sizeof(buf), "\"0x%02x\"", addr);
        out += buf;
      }
    }
    out += "]";
    unlock();
    return out;
  }

  void setHeight(int h) {
    lock();
    height = (h == 32) ? 32 : 64;
    if (present) { initPanel(); flush(); }
    unlock();
  }

  void setPower(bool on) {
    lock();
    powerOn = on;
    if (present) {
      sendCmd(on ? 0xAF : 0xAE);
      if (on) prevValid_ = false;
    }
    unlock();
  }

  void setContrast(uint8_t val) {
    lock();
    contrast = val;
    if (present) { sendCmd(0x81); sendCmd(val); }
    unlock();
  }

  void setInvert(bool inv) {
    lock();
    inverted = inv;
    if (present) sendCmd(inv ? 0xA7 : 0xA6);
    unlock();
  }

  void clearAndFlush() {
    lock();
    dashboardMode = false;
    showEmotionLayout = false;
    clear();
    flush();
    unlock();
  }

  void showEmotionMessage(const std::string& emotion, const std::string& title,
                          const std::string& body, int progress = -1) {
    lock();
    dashboardMode = false;
    showEmotionLayout = true;
    currentEmotion = emotion.empty() ? "neutral" : emotion;
    viewTitle = title;
    viewBody = body;
    viewSub = "";
    viewProgress = progress;
    resetScroll();
    renderCurrentFrame(0.0f);
    unlock();
  }

  void updateBodyText(const std::string& body) {
    lock();
    viewBody = body;
    resetScroll();
    renderCurrentFrame(0.0f);
    unlock();
  }

  void showMessage(const std::string& title, const std::string& l1, const std::string& l2 = "", int progress = -1) {
    lock();
    dashboardMode = false;
    showEmotionLayout = false;
    viewTitle = title;
    viewBody = l1;
    viewSub = l2;
    if (!l2.empty() && hasNonAscii(l1 + l2) && height == 32) {
      viewBody = l1 + "  " + l2;
      viewSub = "";
    }
    viewProgress = progress;
    resetScroll();
    renderCurrentFrame(0.0f);
    unlock();
  }

  void showDashboard(const std::string& hms, bool wifiConn, int rssi, bool apMode,
                     int volume, bool bleConn, const std::string& ledMode, bool lampOn,
                     const std::string& ipStr, bool wakeEnabled) {
    lock();
    if (!present || !powerOn) { unlock(); return; }
    clear();
    drawWifiIcon(1, 0, wifiConn, rssi);
    std::string topMid = !hms.empty() ? hms : (apMode ? "AP SETUP" : "OMNI IDF");
    int tw = (int)topMid.size() * 6;
    drawUtf8Clipped((width - tw) / 2, -2, topMid, 12, width - 22, true);
    drawBleIcon(width - 20, 1, bleConn);
    char vch = (volume == 0) ? 'M' : (volume >= 100 ? 'F' : (char)('0' + (volume / 10)));
    drawAsciiClipped(width - 12, 1, 'V', 0, width, true);
    drawAsciiClipped(width - 6, 1, vch, 0, width, true);
    fillRect(0, 10, width, 1, true);

    bool blink = ((animFrame_ % 18) == 0);
    auto put = [this](int x, int y, bool on) { this->drawPixel(x, y, on); };
    emDrawCircle(put, 9, 22, 7, true);
    if (blink) {
      emDrawLine(put, 6, 21, 8, 21);
      emDrawLine(put, 10, 21, 12, 21);
    } else {
      fillRect(6, 20, 2, 2, true);
      fillRect(10, 20, 2, 2, true);
    }
    emDrawArc(put, 9, 24, 3, 1, false);

    std::string zhLine;
    if (apMode && !wifiConn) {
      zhLine = "配网 192.168.4.1";
    } else if (!wifiConn) {
      zhLine = "未连网 等待配网";
    } else {
      int phase = (animFrame_ / 22) % 3;
      if (phase == 0) {
        zhLine = wakeEnabled ? "小胖待命 喊唤醒" : "小胖待命 按住说";
      } else if (phase == 1) {
        std::string ledZh = (ledMode == "rainbow") ? "彩虹" : (ledMode == "vu" ? "声控" : (ledMode == "off" ? "关" : "呼吸"));
        zhLine = "音" + std::to_string(volume) + "% 灯:" + ledZh + (lampOn ? " 台灯" : "");
      } else {
        zhLine = "IP " + ipStr;
      }
    }
    drawUtf8Clipped(20, 16, zhLine, 20, width - 1, true);
    flush();
    unlock();
  }

  void tick(float micLevel = 0.0f) {
    lock();
    if (!present || !powerOn) { unlock(); return; }
    uint32_t now = omni_millis();
    bool needRedraw = false;

    if (now - lastAnimMs_ >= 180) {
      lastAnimMs_ = now;
      animFrame_++;
      if (showEmotionLayout) needRedraw = true;
    }
    if (!dashboardMode && scrollMax_ > 0 && now - lastScrollMs_ >= 55) {
      lastScrollMs_ = now;
      if (now - scrollStartMs_ >= 750) {
        scrollX_ += 2;
        if (scrollX_ > scrollMax_ + 24) {
          scrollX_ = 0;
          scrollStartMs_ = now;
        }
        needRedraw = true;
      }
    }
    if (needRedraw && !dashboardMode) {
      renderCurrentFrame(micLevel);
    }
    unlock();
  }

 private:
  i2c_master_bus_handle_t bus_ = nullptr;
  i2c_master_dev_handle_t dev_ = nullptr;
  SemaphoreHandle_t mtx_ = nullptr;
  uint8_t fb_[128 * 8] = {0};
  uint8_t prevFb_[128 * 8] = {0};
  bool prevValid_ = false;

  uint32_t animFrame_ = 0;
  uint32_t lastAnimMs_ = 0;
  uint32_t lastScrollMs_ = 0;
  uint32_t scrollStartMs_ = 0;
  int scrollX_ = 0;
  int scrollMax_ = 0;

  void lock() { if (mtx_) xSemaphoreTake(mtx_, portMAX_DELAY); }
  void unlock() { if (mtx_) xSemaphoreGive(mtx_); }

  void clear() { memset(fb_, 0, sizeof(fb_)); }

  void drawPixel(int x, int y, bool on = true) {
    if (x < 0 || x >= width || y < 0 || y >= height) return;
    int idx = x + (y / 8) * width;
    uint8_t bit = 1u << (y & 7);
    if (on) fb_[idx] |= bit;
    else fb_[idx] &= ~bit;
  }

  void fillRect(int x, int y, int w, int h, bool on = true) {
    for (int j = y; j < y + h; j++)
      for (int i = x; i < x + w; i++) drawPixel(i, j, on);
  }

  void drawRect(int x, int y, int w, int h, bool on = true) {
    for (int i = x; i < x + w; i++) { drawPixel(i, y, on); drawPixel(i, y + h - 1, on); }
    for (int j = y; j < y + h; j++) { drawPixel(x, j, on); drawPixel(x + w - 1, j, on); }
  }

  static uint16_t nextUtf8Codepoint(const std::string& s, size_t& idx) {
    uint8_t c0 = (uint8_t)s[idx++];
    if (c0 < 0x80) return c0;
    if ((c0 & 0xE0) == 0xC0 && idx < s.size()) {
      uint8_t c1 = (uint8_t)s[idx++];
      return ((uint16_t)(c0 & 0x1F) << 6) | (c1 & 0x3F);
    }
    if ((c0 & 0xF0) == 0xE0 && idx + 1 < s.size()) {
      uint8_t c1 = (uint8_t)s[idx++];
      uint8_t c2 = (uint8_t)s[idx++];
      return ((uint16_t)(c0 & 0x0F) << 12) | ((uint16_t)(c1 & 0x3F) << 6) | (c2 & 0x3F);
    }
    if ((c0 & 0xF8) == 0xF0 && idx + 2 < s.size()) { idx += 3; return '?'; }
    return '?';
  }

  static bool hasNonAscii(const std::string& s) {
    for (char c : s) if ((uint8_t)c >= 0x80) return true;
    return false;
  }

  static int measureUtf8Width(const std::string& s) {
    int w = 0; size_t i = 0;
    while (i < s.size()) {
      uint16_t cp = nextUtf8Codepoint(s, i);
      w += (cp < 0x80) ? 6 : 13;
    }
    return w;
  }

  void drawAsciiClipped(int x, int y, char c, int clipL, int clipR, bool on = true) {
    if (c < 32 || c > 126) c = '?';
    const uint8_t* glyph = FONT5X7[c - 32];
    for (int col = 0; col < 5; col++) {
      int px = x + col;
      if (px < clipL || px >= clipR) continue;
      uint8_t line = glyph[col];
      for (int row = 0; row < 7; row++)
        if ((line >> row) & 1) drawPixel(px, y + row, on);
    }
  }

  void drawZh12Clipped(int x, int y, uint16_t cp, int clipL, int clipR, bool on = true) {
    const uint8_t* g = findZh12Glyph(cp);
    if (!g) { drawAsciiClipped(x + 2, y + 2, '?', clipL, clipR, on); return; }
    for (int row = 0; row < 12; row++) {
      for (int col = 0; col < 12; col++) {
        int px = x + col;
        if (px < clipL || px >= clipR) continue;
        int bitIdx = row * 12 + col;
        if (g[bitIdx >> 3] & (0x80 >> (bitIdx & 7))) drawPixel(px, y + row, on);
      }
    }
  }

  void drawUtf8Clipped(int x, int y, const std::string& s, int clipL, int clipR, bool on = true) {
    int cx = x; size_t i = 0;
    while (i < s.size()) {
      uint16_t cp = nextUtf8Codepoint(s, i);
      if (cp < 0x80) {
        if (cx + 6 > clipL && cx < clipR) drawAsciiClipped(cx, y + 2, (char)cp, clipL, clipR, on);
        cx += 6;
      } else {
        if (cx + 12 > clipL && cx < clipR) drawZh12Clipped(cx, y, cp, clipL, clipR, on);
        cx += 13;
      }
      if (cx >= clipR) break;
    }
  }

  void drawWifiIcon(int x, int y, bool connected, int rssi) {
    if (!connected) {
      for (int k = 0; k < 5; k++) { drawPixel(x + k, y + 2 + k, true); drawPixel(x + 4 - k, y + 2 + k, true); }
      return;
    }
    int bars = (rssi >= -55) ? 4 : (rssi >= -68 ? 3 : (rssi >= -80 ? 2 : 1));
    for (int b = 0; b < 4; b++) {
      int h = (b + 1) * 2;
      if (b < bars) fillRect(x + b * 2, y + 8 - h, 1, h, true);
      else drawPixel(x + b * 2, y + 7, true);
    }
  }

  void drawBleIcon(int x, int y, bool connected) {
    if (!connected) return;
    fillRect(x + 2, y, 1, 7, true);
    drawPixel(x + 3, y + 1, true); drawPixel(x + 4, y + 2, true);
    drawPixel(x + 3, y + 3, true); drawPixel(x + 1, y + 2, true);
    drawPixel(x + 3, y + 5, true); drawPixel(x + 4, y + 4, true);
    drawPixel(x + 1, y + 4, true);
  }

  void resetScroll() {
    scrollX_ = 0;
    scrollStartMs_ = omni_millis();
    int availW = showEmotionLayout ? (width - 33) : (width - 2);
    int bodyW = measureUtf8Width(viewBody);
    scrollMax_ = (bodyW > availW) ? (bodyW - availW) : 0;
  }

  void renderCurrentFrame(float micLevel) {
    if (!present || !powerOn) return;
    clear();
    auto put = [this](int x, int y, bool on) { this->drawPixel(x, y, on); };

    if (showEmotionLayout) {
      drawEmoji28(put, 1, 2, currentEmotion, animFrame_, micLevel);
      const int rx = 32, rw = width - rx - 1;
      if (!viewTitle.empty()) drawUtf8Clipped(rx, 2, viewTitle, rx, rx + rw, true);
      if (viewProgress >= 0) {
        int pct = std::max(0, std::min(100, viewProgress));
        drawRect(rx, 20, rw, 8, true);
        int fillW = ((rw - 4) * pct) / 100;
        if (fillW > 0) fillRect(rx + 2, 22, fillW, 4, true);
      } else if (!viewBody.empty()) {
        drawUtf8Clipped(rx - scrollX_, 17, viewBody, rx, rx + rw, true);
      }
      flush();
      return;
    }

    bool zh = hasNonAscii(viewTitle) || hasNonAscii(viewBody) || hasNonAscii(viewSub);
    if (zh && height == 32) {
      if (!viewTitle.empty()) {
        fillRect(0, 0, width, 14, true);
        drawUtf8Clipped(2, 1, viewTitle, 1, width - 1, false);
      }
      if (viewProgress >= 0) {
        int pct = std::max(0, std::min(100, viewProgress));
        drawRect(2, 20, width - 4, 9, true);
        int fillW = ((width - 8) * pct) / 100;
        if (fillW > 0) fillRect(4, 22, fillW, 5, true);
      } else if (!viewBody.empty()) {
        drawUtf8Clipped(1 - scrollX_, 17, viewBody, 1, width - 1, true);
      }
      flush();
      return;
    }

    if (!viewTitle.empty()) {
      fillRect(0, 0, width, 10, true);
      drawUtf8Clipped(2, -1, viewTitle, 1, width - 1, false);
    }
    int y = !viewTitle.empty() ? 12 : 1;
    if (!viewBody.empty()) {
      drawUtf8Clipped(1 - scrollX_, y - 2, viewBody, 1, width - 1, true);
      y += 10;
    }
    if (viewProgress >= 0) {
      int pct = std::max(0, std::min(100, viewProgress));
      drawRect(1, height - 9, width - 2, 8, true);
      int fillW = ((width - 6) * pct) / 100;
      if (fillW > 0) fillRect(3, height - 7, fillW, 4, true);
    } else if (!viewSub.empty() && y + 7 <= height) {
      drawUtf8Clipped(1, y - 2, viewSub, 1, width - 1, true);
    }
    flush();
  }

  void sendCmd(uint8_t cmd) {
    if (!dev_) return;
    uint8_t buf[2] = {0x00, cmd};
    i2c_master_transmit(dev_, buf, 2, 50);
  }

  void flush() {
    if (!present || !powerOn || !dev_) return;
    int pages = height / 8;
    // 脏页差量刷新：只向 I2C 传输像素真正发生变化的 page（静止帧 0 字节，时钟秒跳仅 1 page = 3ms）
    uint8_t tx[1 + 128];
    tx[0] = 0x40;
    for (int p = 0; p < pages; p++) {
      const uint8_t* row = fb_ + p * width;
      uint8_t* prev = prevFb_ + p * width;
      if (prevValid_ && memcmp(row, prev, width) == 0) continue;
      // 合并 6 字节地址指令为单次 I2C 事务，比 6 次 sendCmd 快 4x
      uint8_t addrCmd[7] = {0x00, 0x21, 0x00, (uint8_t)(width - 1), 0x22, (uint8_t)p, (uint8_t)p};
      i2c_master_transmit(dev_, addrCmd, sizeof(addrCmd), 50);
      memcpy(tx + 1, row, width);
      i2c_master_transmit(dev_, tx, width + 1, 80);
      memcpy(prev, row, width);
    }
    prevValid_ = true;
  }

  void initPanel() {
    sendCmd(0xAE);
    sendCmd(0xD5); sendCmd(0x80);
    sendCmd(0xA8); sendCmd((uint8_t)(height - 1));
    sendCmd(0xD3); sendCmd(0x00);
    sendCmd(0x40);
    sendCmd(0x8D); sendCmd(0x14);
    sendCmd(0x20); sendCmd(0x00);
    sendCmd(mirrorX ? 0xA1 : 0xA0);
    sendCmd(mirrorY ? 0xC8 : 0xC0);
    sendCmd(0xDA); sendCmd(height == 32 ? 0x02 : 0x12);
    sendCmd(0x81); sendCmd(contrast);
    sendCmd(0xD9); sendCmd(0xF1);
    sendCmd(0xDB); sendCmd(0x40);
    sendCmd(0xA4);
    sendCmd(inverted ? 0xA7 : 0xA6);
    sendCmd(0x2E);
    sendCmd(powerOn ? 0xAF : 0xAE);
    prevValid_ = false;
  }
};
