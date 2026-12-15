#pragma once
/**
 * oled_emojis.h — 21+ 种原厂对齐动态像素 Emoji 表情引擎（28x28 矢量图元绘制）
 *
 * 完整覆盖原厂 xiaozhi v1.9.4 全部情绪名：
 * neutral / happy / laughing / funny / sad / angry / crying / loving /
 * embarrassed / surprised / shocked / thinking / winking / cool / relaxed /
 * delicious / kissy / confident / sleepy / silly / confused
 * 并附加桌面交互专用动画态：listening（聆听声波） / speaking（说话嘴型）
 */

#include <Arduino.h>
#include <math.h>

// 回调式像素绘制模板，解耦 OledSsd1306 具体实现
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
  for (int dy = -r; dy <= r; dy++) {
    for (int dx = -r; dx <= r; dx++) {
      if (dx * dx + dy * dy <= r * r) put(cx + dx, cy + dy, on);
    }
  }
}

template <typename PixelFn>
inline void emFillRect(PixelFn put, int x, int y, int w, int h, bool on = true) {
  for (int j = y; j < y + h; j++)
    for (int i = x; i < x + w; i++) put(i, j, on);
}

// 绘制开口向下(up=true, 笑眼/悲嘴)或开口向上(up=false, 笑嘴)的平滑弧线
template <typename PixelFn>
inline void emDrawArc(PixelFn put, int cx, int cy, int rx, int ry, bool upperHalf, bool on = true) {
  for (int dx = -rx; dx <= rx; dx++) {
    float t = (float)dx / (float)max(1, rx);
    int dy = (int)roundf(sqrtf(max(0.0f, 1.0f - t * t)) * (float)ry);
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

/**
 * 在 (ox, oy) 为左上角的 28x28 区域内绘制动态像素表情。
 * frame: 递增动画帧号（每 ~180ms +1）
 * micLevel: 0.0..1.0（供 listening 态驱动底部声波）
 */
template <typename PixelFn>
inline void drawEmoji28(PixelFn put, int ox, int oy, const String& emotion, uint32_t frame, float micLevel = 0.0f) {
  const int cx = ox + 14;
  const int cy = oy + 14;
  // 清晰圆角外框（可爱机器脸轮廓）
  emDrawCircle(put, cx, cy, 13, true);

  const int lx = cx - 5;
  const int rx = cx + 5;
  const int ey = cy - 3;
  const int my = cy + 5;
  bool blink = ((frame % 18) == 0);
  bool alt = ((frame / 2) % 2) == 1;

  if (emotion == "happy") {
    // 月牙弯笑眼 + 饱满微笑嘴
    emDrawArc(put, lx, ey + 1, 3, 2, true);
    emDrawArc(put, rx, ey + 1, 3, 2, true);
    emDrawArc(put, cx, my - 1, 5, 3, false);
  } else if (emotion == "laughing") {
    // 眯眼大笑 + 半圆张口大笑（带欢快上下抖动）
    int bob = alt ? -1 : 0;
    emDrawLine(put, lx - 3, ey - 1 + bob, lx + 2, ey + 1 + bob);
    emDrawLine(put, lx - 3, ey + 2 + bob, lx + 2, ey + 1 + bob);
    emDrawLine(put, rx + 3, ey - 1 + bob, rx - 2, ey + 1 + bob);
    emDrawLine(put, rx + 3, ey + 2 + bob, rx - 2, ey + 1 + bob);
    emDrawLine(put, cx - 5, my - 1 + bob, cx + 5, my - 1 + bob);
    emDrawArc(put, cx, my - 1 + bob, 5, 4, false);
  } else if (emotion == "funny") {
    // 滑稽斜眼 + 俏皮歪嘴
    emDrawArc(put, lx, ey + 1, 3, 2, true);
    emDrawArc(put, rx, ey + 1, 3, 2, true);
    emFillRect(put, alt ? lx - 2 : lx, ey, 2, 2, true);
    emFillRect(put, alt ? rx - 2 : rx, ey, 2, 2, true);
    emDrawArc(put, cx, my - 1, 6, 3, false);
    emFillRect(put, cx + 2, my + 2, 3, 2, true); // 小舌头
  } else if (emotion == "sad") {
    // 八字愁眉 + 垂眼 + 下撇嘴
    emDrawLine(put, lx - 3, ey - 2, lx + 2, ey - 4);
    emDrawLine(put, rx + 3, ey - 2, rx - 2, ey - 4);
    emFillCircle(put, lx, ey + 1, 2, true);
    emFillCircle(put, rx, ey + 1, 2, true);
    emDrawArc(put, cx, my + 3, 4, 3, true);
  } else if (emotion == "angry") {
    // 倒八字怒眉 + 锐利眼 + 咬牙嘴
    emDrawLine(put, lx - 3, ey - 4, lx + 3, ey - 1);
    emDrawLine(put, rx + 3, ey - 4, rx - 3, ey - 1);
    emFillRect(put, lx - 2, ey, 4, 3, true);
    emFillRect(put, rx - 2, ey, 4, 3, true);
    emDrawLine(put, cx - 5, my + 1, cx + 5, my + 1);
    emDrawLine(put, cx - 4, my + 2, cx + 4, my + 2);
  } else if (emotion == "crying") {
    // 紧闭哭眼 + 动态下落双泪滴
    emDrawLine(put, lx - 3, ey, lx + 2, ey + 2);
    emDrawLine(put, rx + 3, ey, rx - 2, ey + 2);
    int dropY = (int)(frame % 5);
    emFillRect(put, lx - 1, ey + 3 + dropY, 2, 3, true);
    emFillRect(put, rx, ey + 3 + ((dropY + 2) % 5), 2, 3, true);
    emDrawArc(put, cx, my + 3, 4, 3, true);
  } else if (emotion == "loving") {
    // 双爱心眼（脉动大小）+ 甜笑
    emDrawHeart(put, lx, ey, alt);
    emDrawHeart(put, rx, ey, alt);
    emDrawArc(put, cx, my, 4, 2, false);
  } else if (emotion == "embarrassed") {
    // 尴尬小眼 + 额头汗滴 + 波浪嘴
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
    // 圆睁大眼 + 小 O 嘴
    emDrawCircle(put, lx, ey, 3, true); put(lx, ey, true);
    emDrawCircle(put, rx, ey, 3, true); put(rx, ey, true);
    emDrawCircle(put, cx, my + 1, 2, true);
  } else if (emotion == "shocked") {
    // 双圈震惊眼 + 夸张大张口
    emDrawCircle(put, lx, ey, 3, true); emFillRect(put, lx, ey, 1, 1, true);
    emDrawCircle(put, rx, ey, 3, true); emFillRect(put, rx, ey, 1, 1, true);
    emDrawCircle(put, cx, my + 1, 3, true);
    emDrawCircle(put, cx, my + 1, 4, alt);
  } else if (emotion == "thinking") {
    // 眼球左右转动 + 思考斜嘴 + 动态小圆点
    int shift = ((frame / 3) % 3) - 1; // -1, 0, +1
    emDrawCircle(put, lx, ey, 3, true);
    emFillRect(put, lx + shift, ey - 1, 2, 2, true);
    emDrawCircle(put, rx, ey, 3, true);
    emFillRect(put, rx + shift, ey - 1, 2, 2, true);
    emDrawLine(put, cx - 3, my + 1, cx + 3, my);
    int dot = (int)(frame % 3);
    emFillRect(put, cx - 4 + dot * 4, my + 4, 2, 2, true);
  } else if (emotion == "winking") {
    // 左眼圆睁 + 右眼调皮眨眼 + 微笑
    emFillCircle(put, lx, ey, 2, true);
    emDrawLine(put, rx - 3, ey, rx + 3, ey);
    emDrawLine(put, rx - 2, ey - 1, rx + 2, ey - 1);
    emDrawArc(put, cx, my - 1, 5, 3, false);
  } else if (emotion == "cool") {
    // 酷炫大墨镜 + 反光白线 + 自信歪笑
    emFillRect(put, lx - 4, ey - 2, 8, 5, true);
    emFillRect(put, rx - 3, ey - 2, 8, 5, true);
    emDrawLine(put, lx + 4, ey - 1, rx - 3, ey - 1);
    // 墨镜反光斜杠
    put(lx - 2, ey - 1, false); put(lx - 1, ey, false);
    put(rx - 1, ey - 1, false); put(rx, ey, false);
    emDrawLine(put, cx - 3, my + 1, cx + 4, my - 1);
  } else if (emotion == "relaxed") {
    // 舒缓微闭下弧眼 + 淡定微笑
    emDrawArc(put, lx, ey - 1, 3, 2, false);
    emDrawArc(put, rx, ey - 1, 3, 2, false);
    emDrawArc(put, cx, my, 4, 2, false);
  } else if (emotion == "delicious") {
    // 满足弯笑眼 + 吐小舌头舔嘴
    emDrawArc(put, lx, ey + 1, 3, 2, true);
    emDrawArc(put, rx, ey + 1, 3, 2, true);
    emDrawArc(put, cx, my - 1, 5, 2, false);
    int tx = alt ? cx + 1 : cx + 3;
    emFillRect(put, tx, my + 1, 3, 3, true);
  } else if (emotion == "kissy") {
    // 眨眼 + 嘟嘴小“3”+ 右侧飘动小爱心
    emDrawArc(put, lx, ey + 1, 3, 2, true);
    emFillCircle(put, rx, ey, 2, true);
    emDrawLine(put, cx - 1, my - 1, cx + 1, my);
    emDrawLine(put, cx + 1, my, cx - 1, my + 1);
    emDrawLine(put, cx - 1, my + 1, cx + 1, my + 2);
    if (alt) emDrawHeart(put, ox + 24, oy + 6, false);
  } else if (emotion == "confident") {
    // 挑眉 + 笃定眼 + 上扬得意笑
    emDrawLine(put, lx - 3, ey - 4, lx + 2, ey - 3);
    emDrawLine(put, rx - 2, ey - 3, rx + 3, ey - 5);
    emFillCircle(put, lx, ey, 2, true);
    emFillCircle(put, rx, ey, 2, true);
    emDrawArc(put, cx + 1, my - 1, 5, 3, false);
  } else if (emotion == "sleepy") {
    // 半闭困眼 + 呼呼小圆嘴 + 飘动 Z
    emDrawLine(put, lx - 3, ey + 1, lx + 3, ey + 1);
    emDrawLine(put, rx - 3, ey + 1, rx + 3, ey + 1);
    emDrawCircle(put, cx, my + 1, alt ? 2 : 1, true);
    int zx = ox + 21, zy = oy + (alt ? 2 : 4);
    emDrawLine(put, zx, zy, zx + 3, zy);
    emDrawLine(put, zx + 3, zy, zx, zy + 3);
    emDrawLine(put, zx, zy + 3, zx + 3, zy + 3);
  } else if (emotion == "silly") {
    // 一大一小呆萌眼 + 歪舌头
    emDrawCircle(put, lx, ey, 3, true); put(lx, ey, true);
    emFillCircle(put, rx, ey, 1, true);
    emDrawLine(put, cx - 4, my, cx + 4, my);
    emFillRect(put, cx - 1, my + 1, 3, 3, true);
  } else if (emotion == "confused") {
    // 疑惑眼 + 问号弧 + 歪嘴
    emFillCircle(put, lx, ey, 2, true);
    emDrawCircle(put, rx, ey, 3, true);
    emDrawLine(put, cx - 3, my + 2, cx + 3, my);
    // 右上角迷你 "?"
    put(ox + 23, oy + 2, true); put(ox + 24, oy + 2, true);
    put(ox + 25, oy + 3, true); put(ox + 24, oy + 4, true);
    put(ox + 24, oy + 6, true);
  } else if (emotion == "listening") {
    // 专注大眼 + 底部 5 柱实时声波跳动
    emFillCircle(put, lx, ey - 1, 2, true);
    emFillCircle(put, rx, ey - 1, 2, true);
    int baseH = 2 + (int)(constrain(micLevel, 0.0f, 1.0f) * 5.0f);
    for (int i = -2; i <= 2; i++) {
      int h = max(1, min(7, baseH + (((frame + abs(i)) % 2) ? 1 : -1) - abs(i)));
      emFillRect(put, cx + i * 3 - 1, my + 4 - h, 2, h, true);
    }
  } else if (emotion == "speaking") {
    // 灵动亮眼 + 随播放帧开合说话嘴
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
    // neutral 默认待命：清澈大眼 + 定时自然眨眼 + 温和微笑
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
