#pragma once
/**
 * oled_ssd1306.h — 零外部依赖极速 I2C SSD1306 OLED 驱动（v1.2：简体中文 + 21+ 动态表情 + 跑马灯字幕 + 图形状态栏）
 *
 * 特性：
 * 1. 自动探测 0x3C / 0x3D，兼容 128x32 / 128x64，水平寻址模式防乱码；
 * 2. 内置 5x7 ASCII + 3,811 字 12x12 简体中文点阵（font_zh12.h），支持任意 UTF-8 中英混排；
 * 3. 内置 21+ 种原厂对齐动态像素 Emoji（oled_emojis.h），带眨眼/声波/说话嘴型动画；
 * 4. 超长中文/英文正文自动启动丝滑水平跑马灯滚动（像素级裁剪窗口，绝不遮挡左侧表情）；
 * 5. 中文图形仪表盘：顶部 Wi-Fi 4 格信号图标 + 精准 NTP 时钟 + 蓝牙图标 + 底部待命小表情与中文状态。
 */

#include <Arduino.h>
#include <Wire.h>
#include "hw_config.h"
#include "font_zh12.h"
#include "oled_emojis.h"

// 紧凑 5x7 ASCII 字模（0x20 空格 ~ 0x7E '~'）
static const uint8_t FONT5X7[][5] PROGMEM = {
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

  // 当前画面模式与动态表情/滚动状态
  String currentEmotion = "neutral";
  bool showEmotionLayout = false;
  String viewTitle = "ESP32-OMNI";
  String viewBody = "";
  String viewSub = "";
  int viewProgress = -1;

  bool begin(int sda = PIN_OLED_SDA, int scl = PIN_OLED_SCL, int h = OLED_DEFAULT_H) {
    height = (h == 32) ? 32 : 64;
    Wire.begin(sda, scl, 400000);
    if (probeAddr(0x3C)) {
      i2cAddr = 0x3C;
      present = true;
    } else if (probeAddr(0x3D)) {
      i2cAddr = 0x3D;
      present = true;
    } else {
      present = false;
      return false;
    }
    initPanel();
    clear();
    flush();
    return true;
  }

  void setHeight(int h) {
    height = (h == 32) ? 32 : 64;
    if (present) {
      initPanel();
      flush();
    }
  }

  void setMirror(bool mx, bool my) {
    mirrorX = mx;
    mirrorY = my;
    if (!present) return;
    sendCmd(mx ? 0xA1 : 0xA0);
    sendCmd(my ? 0xC8 : 0xC0);
  }

  void setPower(bool on) {
    powerOn = on;
    if (!present) return;
    sendCmd(on ? 0xAF : 0xAE);
  }

  void setContrast(uint8_t val) {
    contrast = val;
    if (!present) return;
    sendCmd(0x81);
    sendCmd(val);
  }

  void setInvert(bool inv) {
    inverted = inv;
    if (!present) return;
    sendCmd(inv ? 0xA7 : 0xA6);
  }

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
    for (int i = x; i < x + w; i++) {
      drawPixel(i, y, on);
      drawPixel(i, y + h - 1, on);
    }
    for (int j = y; j < y + h; j++) {
      drawPixel(x, j, on);
      drawPixel(x + w - 1, j, on);
    }
  }

  // 安全解码单 UTF-8 字符为 Unicode 码点
  static uint16_t nextUtf8Codepoint(const String& s, size_t& idx) {
    uint8_t c0 = (uint8_t)s[idx++];
    if (c0 < 0x80) return c0;
    if ((c0 & 0xE0) == 0xC0 && idx < s.length()) {
      uint8_t c1 = (uint8_t)s[idx++];
      return ((uint16_t)(c0 & 0x1F) << 6) | (c1 & 0x3F);
    }
    if ((c0 & 0xF0) == 0xE0 && idx + 1 < s.length()) {
      uint8_t c1 = (uint8_t)s[idx++];
      uint8_t c2 = (uint8_t)s[idx++];
      return ((uint16_t)(c0 & 0x0F) << 12) | ((uint16_t)(c1 & 0x3F) << 6) | (c2 & 0x3F);
    }
    if ((c0 & 0xF8) == 0xF0 && idx + 2 < s.length()) {
      idx += 3;
      return '?';
    }
    return '?';
  }

  static bool hasNonAscii(const String& s) {
    for (size_t i = 0; i < s.length(); i++) {
      if ((uint8_t)s[i] >= 0x80) return true;
    }
    return false;
  }

  // 测量 UTF-8 字符串在 12px 混排模式下的总像素宽
  static int measureUtf8Width(const String& s) {
    int w = 0;
    size_t i = 0;
    while (i < s.length()) {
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
      uint8_t line = pgm_read_byte(glyph + col);
      for (int row = 0; row < 7; row++) {
        if ((line >> row) & 1) drawPixel(px, y + row, on);
      }
    }
  }

  void drawZh12Clipped(int x, int y, uint16_t cp, int clipL, int clipR, bool on = true) {
    const uint8_t* g = findZh12Glyph(cp);
    if (!g) {
      drawAsciiClipped(x + 2, y + 2, '?', clipL, clipR, on);
      return;
    }
    for (int row = 0; row < 12; row++) {
      for (int col = 0; col < 12; col++) {
        int px = x + col;
        if (px < clipL || px >= clipR) continue;
        int bitIdx = row * 12 + col;
        uint8_t b = pgm_read_byte(g + (bitIdx >> 3));
        if (b & (0x80 >> (bitIdx & 7))) {
          drawPixel(px, y + row, on);
        }
      }
    }
  }

  // 在 [clipL, clipR) 裁剪窗内绘制中英混排 12px 高度文本
  void drawUtf8Clipped(int x, int y, const String& s, int clipL, int clipR, bool on = true) {
    int cx = x;
    size_t i = 0;
    while (i < s.length()) {
      uint16_t cp = nextUtf8Codepoint(s, i);
      if (cp < 0x80) {
        if (cx + 6 > clipL && cx < clipR) {
          drawAsciiClipped(cx, y + 2, (char)cp, clipL, clipR, on);
        }
        cx += 6;
      } else {
        if (cx + 12 > clipL && cx < clipR) {
          drawZh12Clipped(cx, y, cp, clipL, clipR, on);
        }
        cx += 13;
      }
      if (cx >= clipR) break;
    }
  }

  void drawText(int x, int y, const String& s, bool on = true) {
    drawUtf8Clipped(x, y, s, 0, width, on);
  }

  // 绘制顶部 Wi-Fi 信号格图标（4 格，x..x+7, y..y+7）
  void drawWifiIcon(int x, int y, bool connected, int rssi) {
    if (!connected) {
      // 未连接画小 X
      for (int k = 0; k < 5; k++) {
        drawPixel(x + k, y + 2 + k, true);
        drawPixel(x + 4 - k, y + 2 + k, true);
      }
      return;
    }
    int bars = (rssi >= -55) ? 4 : (rssi >= -68 ? 3 : (rssi >= -80 ? 2 : 1));
    for (int b = 0; b < 4; b++) {
      int h = (b + 1) * 2;
      if (b < bars) fillRect(x + b * 2, y + 8 - h, 1, h, true);
      else drawPixel(x + b * 2, y + 7, true);
    }
  }

  // 绘制迷你蓝牙图标（5x7）
  void drawBleIcon(int x, int y, bool connected) {
    if (!connected) return;
    fillRect(x + 2, y, 1, 7, true);
    drawPixel(x + 3, y + 1, true); drawPixel(x + 4, y + 2, true);
    drawPixel(x + 3, y + 3, true); drawPixel(x + 1, y + 2, true);
    drawPixel(x + 3, y + 5, true); drawPixel(x + 4, y + 4, true);
    drawPixel(x + 1, y + 4, true);
  }

  // 设置「左表情 + 右中文标题与自动滚动正文」模式（支持全部 21+ 情绪）
  void showEmotionMessage(const String& emotion, const String& title, const String& body, int progress = -1) {
    dashboardMode = false;
    showEmotionLayout = true;
    currentEmotion = emotion.length() > 0 ? emotion : "neutral";
    viewTitle = title;
    viewBody = body;
    viewSub = "";
    viewProgress = progress;
    resetScroll();
    renderCurrentFrame(0.0f);
  }

  // 通用中英混排消息（兼容旧调用；若含中文自动切换 12px 清晰双行 + 跑马灯滚动）
  void showMessage(const String& title, const String& l1, const String& l2 = "",
                   const String& l3 = "", const String& l4 = "", int progress = -1) {
    showEmotionLayout = false;
    viewTitle = title;
    viewBody = l1;
    viewSub = l2;
    if (l2.length() > 0 && hasNonAscii(l1 + l2) && height == 32) {
      viewBody = l1 + "  " + l2;
      viewSub = "";
    }
    viewProgress = progress;
    resetScroll();
    renderCurrentFrame(0.0f);
    (void)l3; (void)l4;
  }

  // 绘制全新中文图形仪表盘（顶部信号+时钟+蓝牙，底部动态待命小表情+中文状态）
  void showDashboard(const String& hms, bool wifiConn, int rssi, bool apMode,
                     int volume, bool bleConn, const String& ledMode, bool lampOn, const String& ipStr) {
    if (!present || !powerOn) return;
    clear();
    // 顶部状态栏 (y=0..8)
    drawWifiIcon(1, 0, wifiConn, rssi);
    String topMid = hms.length() > 0 ? hms : (apMode ? "AP SETUP" : "OMNI v1.2");
    int tw = (int)topMid.length() * 6;
    drawUtf8Clipped((width - tw) / 2, -2, topMid, 12, width - 22, true);
    drawBleIcon(width - 20, 1, bleConn);
    // 右上角音量百分比简写或静音 X
    String vtag = (volume == 0) ? "M" : (String(volume / 10));
    drawAsciiClipped(width - 12, 1, 'V', 0, width, true);
    drawAsciiClipped(width - 6, 1, vtag[0], 0, width, true);
    // 分割线 y=10
    fillRect(0, 10, width, 1, true);

    // 下半区 (y=13..31)：左迷你眨眼小脸 + 右 12px 中文状态
    bool blink = ((animFrame_ % 18) == 0);
    // 16x16 迷你圆脸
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

    String zhLine;
    if (apMode && !wifiConn) {
      zhLine = "配网 192.168.4.1";
    } else if (!wifiConn) {
      zhLine = "未连网 等待配网";
    } else {
      String ledZh = (ledMode == "rainbow") ? "彩虹" : (ledMode == "vu" ? "声控" : (ledMode == "off" ? "关" : "呼吸"));
      zhLine = "待命 音" + String(volume) + "% 灯:" + ledZh + (lampOn ? " 台灯开" : "");
      if (ipStr.length() > 0 && ((animFrame_ / 20) % 2 == 1)) {
        zhLine = "IP " + ipStr;
      }
    }
    drawUtf8Clipped(20, 16, zhLine, 20, width - 1, true);
    flush();
  }

  // 主循环非阻塞驱动：刷新表情动画（~180ms）与长文本丝滑水平跑马灯（~55ms）
  void tick(float micLevel = 0.0f) {
    if (!present || !powerOn) return;
    uint32_t now = millis();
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
  }

  // 允许直接推送 128x32 原始 512 字节帧缓冲（供生僻字/自定义图案扩展）
  bool drawRawBitmap(const uint8_t* data, size_t len) {
    size_t expected = (size_t)(width * (height / 8));
    if (!data || len < expected) return false;
    dashboardMode = false;
    showEmotionLayout = false;
    scrollMax_ = 0;
    memcpy(fb_, data, expected);
    flush();
    return true;
  }

  void flush() {
    if (!present || !powerOn) return;
    int pages = height / 8;
    sendCmd(0x21); sendCmd(0x00); sendCmd((uint8_t)(width - 1));
    sendCmd(0x22); sendCmd(0x00); sendCmd((uint8_t)(pages - 1));
    int totalBytes = width * pages;
    for (int off = 0; off < totalBytes; off += 16) {
      Wire.beginTransmission(i2cAddr);
      Wire.write(0x40);
      Wire.write(&fb_[off], 16);
      Wire.endTransmission();
    }
  }

 private:
  uint8_t fb_[128 * 8] = {0};
  uint32_t animFrame_ = 0;
  uint32_t lastAnimMs_ = 0;
  uint32_t lastScrollMs_ = 0;
  uint32_t scrollStartMs_ = 0;
  int scrollX_ = 0;
  int scrollMax_ = 0;

  void resetScroll() {
    scrollX_ = 0;
    scrollStartMs_ = millis();
    int availW = showEmotionLayout ? (width - 33) : (width - 2);
    int bodyW = measureUtf8Width(viewBody);
    scrollMax_ = (bodyW > availW) ? (bodyW - availW) : 0;
  }

  void renderCurrentFrame(float micLevel) {
    if (!present || !powerOn) return;
    clear();
    auto put = [this](int x, int y, bool on) { this->drawPixel(x, y, on); };

    if (showEmotionLayout) {
      // 左侧 28x28 动态表情 + 右侧两行 12px 中文（正文超宽自动丝滑水平滚动）
      drawEmoji28(put, 1, 2, currentEmotion, animFrame_, micLevel);
      const int rx = 32;
      const int rw = width - rx - 1;
      if (viewTitle.length() > 0) {
        drawUtf8Clipped(rx, 2, viewTitle, rx, rx + rw, true);
      }
      if (viewProgress >= 0) {
        int pct = constrain(viewProgress, 0, 100);
        drawRect(rx, 20, rw, 8, true);
        int fillW = ((rw - 4) * pct) / 100;
        if (fillW > 0) fillRect(rx + 2, 22, fillW, 4, true);
      } else if (viewBody.length() > 0) {
        drawUtf8Clipped(rx - scrollX_, 17, viewBody, rx, rx + rw, true);
      }
      flush();
      return;
    }

    // 非表情消息模式：智能识别是否含中文
    bool zh = hasNonAscii(viewTitle) || hasNonAscii(viewBody) || hasNonAscii(viewSub);
    if (zh && height == 32) {
      // 128x32 简体中文清晰双行布局：顶部 14px 反白中文标题栏 + 底部 12px 自动滚动中文正文
      if (viewTitle.length() > 0) {
        fillRect(0, 0, width, 14, true);
        drawUtf8Clipped(2, 1, viewTitle, 1, width - 1, false);
      }
      if (viewProgress >= 0) {
        int pct = constrain(viewProgress, 0, 100);
        drawRect(2, 20, width - 4, 9, true);
        int fillW = ((width - 8) * pct) / 100;
        if (fillW > 0) fillRect(4, 22, fillW, 5, true);
      } else if (viewBody.length() > 0) {
        drawUtf8Clipped(1 - scrollX_, 17, viewBody, 1, width - 1, true);
      }
      flush();
      return;
    }

    // 纯 ASCII 紧凑三行模式（128x32）或四行模式（128x64）
    if (viewTitle.length() > 0) {
      fillRect(0, 0, width, 10, true);
      drawUtf8Clipped(2, -1, viewTitle, 1, width - 1, false);
    }
    int y = (viewTitle.length() > 0) ? 12 : 1;
    if (viewBody.length() > 0) {
      drawUtf8Clipped(1 - scrollX_, y - 2, viewBody, 1, width - 1, true);
      y += 10;
    }
    if (viewProgress >= 0) {
      int pct = constrain(viewProgress, 0, 100);
      drawRect(1, height - 9, width - 2, 8, true);
      int fillW = ((width - 6) * pct) / 100;
      if (fillW > 0) fillRect(3, height - 7, fillW, 4, true);
    } else if (viewSub.length() > 0 && y + 7 <= height) {
      drawUtf8Clipped(1, y - 2, viewSub, 1, width - 1, true);
    }
    flush();
  }

  bool probeAddr(uint8_t addr) {
    Wire.beginTransmission(addr);
    return Wire.endTransmission() == 0;
  }

  void sendCmd(uint8_t cmd) {
    Wire.beginTransmission(i2cAddr);
    Wire.write(0x00);
    Wire.write(cmd);
    Wire.endTransmission();
  }

  void initPanel() {
    sendCmd(0xAE);
    sendCmd(0xD5); sendCmd(0x80);
    sendCmd(0xA8); sendCmd((uint8_t)(height - 1));
    sendCmd(0xD3); sendCmd(0x00);
    sendCmd(0x40);
    sendCmd(0x8D); sendCmd(0x14);
    sendCmd(0x20); sendCmd(0x00); // 水平寻址（同 esp_lcd_panel_ssd1306）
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
  }
};
