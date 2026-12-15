#pragma once
/**
 * oled_emojis.h — 纯 C++ ESP-IDF 版 23 种动态像素 Emoji 表情引擎（28x28 矢量图元绘制）
 */

#include <stdint.h>
#include <stdlib.h>
#include <math.h>
#include <algorithm>
#include <string>

template <typename PixelFn>
inline void emDrawLine(PixelFn put, int x0, int y0, int x1, int y1, bool on = true) {
  int dx = abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
  int dy = -abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
  int err = dx + dy;
  while (true) {
    put(x0, y0, on);
    if (x0 == x1 && y0 == y1) break;
    int e2 = 2 * err;
    if (e2 >= dy) { err += dy; x0 += sx; }
    if (e2 <= dx) { err += dx; y0 += sy; }
  }
}

template <typename PixelFn>
inline void emDrawCircle(PixelFn put, int cx, int cy, int r, bool on = true) {
  int x = r, y = 0, err = 1 - r;
  while (x >= y) {
    put(cx + x, cy + y, on); put(cx + y, cy + x, on);
    put(cx - y, cy + x, on); put(cx - x, cy + y, on);
    put(cx - x, cy - y, on); put(cx - y, cy - x, on);
    put(cx + y, cy - x, on); put(cx + x, cy - y, on);
    y++;
    if (err < 0) err += 2 * y + 1;
    else { x--; err += 2 * (y - x + 1); }
  }
}

template <typename PixelFn>
inline void emFillCircle(PixelFn put, int cx, int cy, int r, bool on = true) {
  for (int dy = -r; dy <= r; dy++)
    for (int dx = -r; dx <= r; dx++)
      if (dx * dx + dy * dy <= r * r) put(cx + dx, cy + dy, on);
}

template <typename PixelFn>
inline void emFillRect(PixelFn put, int x, int y, int w, int h, bool on = true) {
  for (int j = y; j < y + h; j++)
    for (int i = x; i < x + w; i++) put(i, j, on);
}

template <typename PixelFn>
inline void emDrawArc(PixelFn put, int cx, int cy, int rx, int ry, bool upperHalf, bool on = true) {
  for (int dx = -rx; dx <= rx; dx++) {
    float t = (float)dx / (float)std::max(1, rx);
    int dy = (int)roundf(sqrtf(std::max(0.0f, 1.0f - t * t)) * (float)ry);
    int y = upperHalf ? (cy - dy) : (cy + dy);
    put(cx + dx, y, on);
    put(cx + dx, y + (upperHalf ? 1 : -1), on);
  }
}

template <typename PixelFn>
inline void emDrawHeart(PixelFn put, int cx, int cy, bool big) {
  if (big) {
    emFillCircle(put, cx - 2, cy - 1, 2, true);
    emFillCircle(put, cx + 2, cy - 1, 2, true);
    emFillRect(put, cx - 3, cy, 7, 2, true);
    emFillRect(put, cx - 2, cy + 2, 5, 1, true);
    emFillRect(put, cx - 1, cy + 3, 3, 1, true);
    put(cx, cy + 4, true);
  } else {
    put(cx - 2, cy - 1, true); put(cx - 1, cy - 1, true); put(cx + 1, cy - 1, true); put(cx + 2, cy - 1, true);
    emFillRect(put, cx - 2, cy, 5, 2, true);
    emFillRect(put, cx - 1, cy + 2, 3, 1, true);
    put(cx, cy + 3, true);
  }
}

template <typename PixelFn>
inline void drawEmoji28(PixelFn put, int ox, int oy, const std::string& emotion, uint32_t frame, float micLevel = 0.0f) {
  const int cx = ox + 14, cy = oy + 14;
  emDrawCircle(put, cx, cy, 13, true);

  const int lx = cx - 5, rx = cx + 5, ey = cy - 3, my = cy + 5;
  bool blink = ((frame % 18) == 0);
  bool alt = ((frame / 2) % 2) == 1;

  if (emotion == "happy") {
    emDrawArc(put, lx, ey + 1, 3, 2, true);
    emDrawArc(put, rx, ey + 1, 3, 2, true);
    emDrawArc(put, cx, my - 1, 5, 3, false);
  } else if (emotion == "laughing") {
    int bob = alt ? -1 : 0;
    emDrawLine(put, lx - 3, ey - 1 + bob, lx + 2, ey + 1 + bob);
    emDrawLine(put, lx - 3, ey + 2 + bob, lx + 2, ey + 1 + bob);
    emDrawLine(put, rx + 3, ey - 1 + bob, rx - 2, ey + 1 + bob);
    emDrawLine(put, rx + 3, ey + 2 + bob, rx - 2, ey + 1 + bob);
    emDrawLine(put, cx - 5, my - 1 + bob, cx + 5, my - 1 + bob);
    emDrawArc(put, cx, my - 1 + bob, 5, 4, false);
  } else if (emotion == "funny") {
    emDrawArc(put, lx, ey + 1, 3, 2, true);
    emDrawArc(put, rx, ey + 1, 3, 2, true);
    emFillRect(put, alt ? lx - 2 : lx, ey, 2, 2, true);
    emFillRect(put, alt ? rx - 2 : rx, ey, 2, 2, true);
    emDrawArc(put, cx, my - 1, 6, 3, false);
    emFillRect(put, cx + 2, my + 2, 3, 2, true);
  } else if (emotion == "sad") {
    emDrawLine(put, lx - 3, ey - 2, lx + 2, ey - 4);
    emDrawLine(put, rx + 3, ey - 2, rx - 2, ey - 4);
    emFillCircle(put, lx, ey + 1, 2, true);
    emFillCircle(put, rx, ey + 1, 2, true);
    emDrawArc(put, cx, my + 3, 4, 3, true);
  } else if (emotion == "angry") {
    emDrawLine(put, lx - 3, ey - 4, lx + 3, ey - 1);
    emDrawLine(put, rx + 3, ey - 4, rx - 3, ey - 1);
    emFillRect(put, lx - 2, ey, 4, 3, true);
    emFillRect(put, rx - 2, ey, 4, 3, true);
    emDrawLine(put, cx - 5, my + 1, cx + 5, my + 1);
    emDrawLine(put, cx - 4, my + 2, cx + 4, my + 2);
  } else if (emotion == "crying") {
    emDrawLine(put, lx - 3, ey, lx + 2, ey + 2);
    emDrawLine(put, rx + 3, ey, rx - 2, ey + 2);
    int dropY = (int)(frame % 5);
    emFillRect(put, lx - 1, ey + 3 + dropY, 2, 3, true);
    emFillRect(put, rx, ey + 3 + ((dropY + 2) % 5), 2, 3, true);
    emDrawArc(put, cx, my + 3, 4, 3, true);
  } else if (emotion == "loving") {
    emDrawHeart(put, lx, ey, alt);
    emDrawHeart(put, rx, ey, alt);
    emDrawArc(put, cx, my, 4, 2, false);
  } else if (emotion == "embarrassed") {
    emFillRect(put, lx - 1, ey, 3, 2, true);
    emFillRect(put, rx - 1, ey, 3, 2, true);
    int sy = ey - 5 + (alt ? 1 : 0);
    emFillRect(put, ox + 21, sy, 2, 4, true);
    put(ox + 22, sy - 1, true);
    emDrawLine(put, cx - 4, my + 1, cx - 2, my);
    emDrawLine(put, cx - 2, my, cx, my + 1);
    emDrawLine(put, cx, my + 1, cx + 2, my);
    emDrawLine(put, cx + 2, my, cx + 4, my + 1);
  } else if (emotion == "surprised") {
    emDrawCircle(put, lx, ey, 3, true); put(lx, ey, true);
    emDrawCircle(put, rx, ey, 3, true); put(rx, ey, true);
    emDrawCircle(put, cx, my + 1, 2, true);
  } else if (emotion == "shocked") {
    emDrawCircle(put, lx, ey, 3, true); emFillRect(put, lx, ey, 1, 1, true);
    emDrawCircle(put, rx, ey, 3, true); emFillRect(put, rx, ey, 1, 1, true);
    emDrawCircle(put, cx, my + 1, 3, true);
    emDrawCircle(put, cx, my + 1, 4, alt);
  } else if (emotion == "thinking") {
    int shift = ((frame / 3) % 3) - 1;
    emDrawCircle(put, lx, ey, 3, true);
    emFillRect(put, lx + shift, ey - 1, 2, 2, true);
    emDrawCircle(put, rx, ey, 3, true);
    emFillRect(put, rx + shift, ey - 1, 2, 2, true);
    emDrawLine(put, cx - 3, my + 1, cx + 3, my);
    int dot = (int)(frame % 3);
    emFillRect(put, cx - 4 + dot * 4, my + 4, 2, 2, true);
  } else if (emotion == "winking") {
    emFillCircle(put, lx, ey, 2, true);
    emDrawLine(put, rx - 3, ey, rx + 3, ey);
    emDrawLine(put, rx - 2, ey - 1, rx + 2, ey - 1);
    emDrawArc(put, cx, my - 1, 5, 3, false);
  } else if (emotion == "cool") {
    emFillRect(put, lx - 4, ey - 2, 8, 5, true);
    emFillRect(put, rx - 3, ey - 2, 8, 5, true);
    emDrawLine(put, lx + 4, ey - 1, rx - 3, ey - 1);
    put(lx - 2, ey - 1, false); put(lx - 1, ey, false);
    put(rx - 1, ey - 1, false); put(rx, ey, false);
    emDrawLine(put, cx - 3, my + 1, cx + 4, my - 1);
  } else if (emotion == "relaxed") {
    emDrawArc(put, lx, ey - 1, 3, 2, false);
    emDrawArc(put, rx, ey - 1, 3, 2, false);
    emDrawArc(put, cx, my, 4, 2, false);
  } else if (emotion == "delicious") {
    emDrawArc(put, lx, ey + 1, 3, 2, true);
    emDrawArc(put, rx, ey + 1, 3, 2, true);
    emDrawArc(put, cx, my - 1, 5, 2, false);
    emFillRect(put, alt ? cx + 1 : cx + 3, my + 1, 3, 3, true);
  } else if (emotion == "kissy") {
    emDrawArc(put, lx, ey + 1, 3, 2, true);
    emFillCircle(put, rx, ey, 2, true);
    emDrawLine(put, cx - 1, my - 1, cx + 1, my);
    emDrawLine(put, cx + 1, my, cx - 1, my + 1);
    emDrawLine(put, cx - 1, my + 1, cx + 1, my + 2);
    if (alt) emDrawHeart(put, ox + 24, oy + 6, false);
  } else if (emotion == "confident") {
    emDrawLine(put, lx - 3, ey - 4, lx + 2, ey - 3);
    emDrawLine(put, rx - 2, ey - 3, rx + 3, ey - 5);
    emFillCircle(put, lx, ey, 2, true);
    emFillCircle(put, rx, ey, 2, true);
    emDrawArc(put, cx + 1, my - 1, 5, 3, false);
  } else if (emotion == "sleepy") {
    emDrawLine(put, lx - 3, ey + 1, lx + 3, ey + 1);
    emDrawLine(put, rx - 3, ey + 1, rx + 3, ey + 1);
    emDrawCircle(put, cx, my + 1, alt ? 2 : 1, true);
    int zx = ox + 21, zy = oy + (alt ? 2 : 4);
    emDrawLine(put, zx, zy, zx + 3, zy);
    emDrawLine(put, zx + 3, zy, zx, zy + 3);
    emDrawLine(put, zx, zy + 3, zx + 3, zy + 3);
  } else if (emotion == "silly") {
    emDrawCircle(put, lx, ey, 3, true); put(lx, ey, true);
    emFillCircle(put, rx, ey, 1, true);
    emDrawLine(put, cx - 4, my, cx + 4, my);
    emFillRect(put, cx - 1, my + 1, 3, 3, true);
  } else if (emotion == "confused") {
    emFillCircle(put, lx, ey, 2, true);
    emDrawCircle(put, rx, ey, 3, true);
    emDrawLine(put, cx - 3, my + 2, cx + 3, my);
    put(ox + 23, oy + 2, true); put(ox + 24, oy + 2, true);
    put(ox + 25, oy + 3, true); put(ox + 24, oy + 4, true);
    put(ox + 24, oy + 6, true);
  } else if (emotion == "listening") {
    emFillCircle(put, lx, ey - 1, 2, true);
    emFillCircle(put, rx, ey - 1, 2, true);
    float lvl = std::max(0.0f, std::min(1.0f, micLevel));
    int baseH = 2 + (int)(lvl * 5.0f);
    for (int i = -2; i <= 2; i++) {
      int h = std::max(1, std::min(7, baseH + (((frame + abs(i)) % 2) ? 1 : -1) - abs(i)));
      emFillRect(put, cx + i * 3 - 1, my + 4 - h, 2, h, true);
    }
  } else if (emotion == "speaking") {
    if (blink) {
      emDrawLine(put, lx - 2, ey, lx + 2, ey);
      emDrawLine(put, rx - 2, ey, rx + 2, ey);
    } else {
      emFillCircle(put, lx, ey, 2, true);
      emFillCircle(put, rx, ey, 2, true);
    }
    int mouthH = (frame % 3 == 0) ? 1 : ((frame % 3 == 1) ? 3 : 2);
    emFillRect(put, cx - 4, my - mouthH / 2, 9, mouthH + 1, true);
  } else {
    if (blink) {
      emDrawLine(put, lx - 3, ey, lx + 3, ey);
      emDrawLine(put, rx - 3, ey, rx + 3, ey);
    } else {
      emFillCircle(put, lx, ey, 2, true);
      emFillCircle(put, rx, ey, 2, true);
    }
    emDrawArc(put, cx, my, 4, 2, false);
  }
}
