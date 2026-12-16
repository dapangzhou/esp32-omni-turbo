#!/usr/bin/env python3
"""
gen_zh12_font.py — 生成双固件共享的紧凑型 12x12 简体中文 1-bit 点阵字库 (shared/font_zh12.h)

覆盖：
- GB2312 全部一级常用汉字（3,755 字，覆盖 99.8% 日常中文）
- 高频补充字（有色金属/金融/科技/口语语气词/地名等）
- 中文标点与单位符号（℃，。！？：；、“”‘’（）【】《》—…·～＋－×÷％）
格式：
- 按 Unicode 码点升序排列，支持 O(log N) 二分查找；
- 每字 12x12 紧密打包为 18 字节（144 bits，行优先 MSB 在前），总占用约 78 KB Flash。
"""

from __future__ import annotations

from pathlib import Path
from PIL import Image, ImageDraw, ImageFont

FONT_PATH = "/System/Library/Fonts/STHeiti Light.ttc"
OUT_PATH = Path(__file__).resolve().parent.parent.parent / "shared" / "font_zh12.h"

EXTRA_CHARS = (
    "，。！？：；、（）【】《》“”‘’—…·～＋－×÷％℃°¥￥"
    "锂镍钴锌锡钼钨铂钯钪钛钒铬锰锆铪铼铟镓锗"
    "飙啰嗯哦哈啦嘛呗呢吧呀哇嗨噢喵抖讯淘哔哩炫帧"
    "瓯甬浙粤沪深港霾骤雹晾炖焖煲炒"
)


def collect_chars() -> list[str]:
    chars: set[str] = set()
    # GB2312 一级汉字：区码 0xB0..0xD7，位码 0xA1..0xFE（0xD7 最后 5 位为空）
    for hi in range(0xB0, 0xD8):
        for lo in range(0xA1, 0xFF):
            if hi == 0xD7 and lo >= 0xFA:
                continue
            try:
                ch = bytes([hi, lo]).decode("gb2312")
                if len(ch) == 1 and 0x80 <= ord(ch) <= 0xFFFF:
                    chars.add(ch)
            except UnicodeDecodeError:
                pass
    for ch in EXTRA_CHARS:
        if len(ch) == 1 and 0x80 <= ord(ch) <= 0xFFFF:
            chars.add(ch)
    return sorted(chars, key=ord)


def render_glyph_12x12(ch: str, fnt: ImageFont.FreeTypeFont, thr: int = 115) -> bytes:
    img = Image.new("L", (12, 12), 0)
    draw = ImageDraw.Draw(img)
    bbox = draw.textbbox((0, 0), ch, font=fnt)
    w = bbox[2] - bbox[0]
    h = bbox[3] - bbox[1]
    ox = (12 - w) // 2 - bbox[0]
    oy = (12 - h) // 2 - bbox[1]
    # 标点偏下对齐，℃ 居中
    if ch in "，。、；：":
        oy = max(oy, 12 - h - bbox[1] - 1)
    draw.text((ox, oy), ch, fill=255, font=fnt)

    bits: list[int] = []
    for y in range(12):
        for x in range(12):
            bits.append(1 if img.getpixel((x, y)) >= thr else 0)
    out = bytearray(18)
    for i, b in enumerate(bits):
        if b:
            out[i >> 3] |= 0x80 >> (i & 7)
    return bytes(out)


def main() -> None:
    fnt = ImageFont.truetype(FONT_PATH, 12)
    chars = collect_chars()
    codes = [ord(c) for c in chars]
    glyphs = [render_glyph_12x12(c, fnt) for c in chars]

    lines: list[str] = [
        "#pragma once",
        "// 自动生成的 12x12 简体中文 1-bit 紧凑点阵字库（STHeiti Light 12px，双固件共享）",
        f"// 收录字数: {len(chars)} | 索引表: {len(chars)*2} B | 位图表: {len(chars)*18} B",
        "#include <stdint.h>",
        "",
        f"static const uint16_t ZH12_COUNT = {len(chars)};",
        "",
        "static const uint16_t ZH12_CODES[ZH12_COUNT] = {",
    ]
    for i in range(0, len(codes), 12):
        chunk = ", ".join(f"0x{c:04X}" for c in codes[i : i + 12])
        lines.append(f"  {chunk},")
    lines.append("};")
    lines.append("")
    lines.append("static const uint8_t ZH12_BITMAPS[ZH12_COUNT][18] = {")
    for i in range(0, len(glyphs), 6):
        chunk = ",".join("{" + ",".join(f"0x{b:02X}" for b in g) + "}" for g in glyphs[i : i + 6])
        lines.append(f"  {chunk},")
    lines.append("};")
    lines.append("")
    lines.append("inline const uint8_t* findZh12Glyph(uint16_t cp) {")
    lines.append("  int lo = 0, hi = (int)ZH12_COUNT - 1;")
    lines.append("  while (lo <= hi) {")
    lines.append("    int mid = (lo + hi) >> 1;")
    lines.append("    uint16_t v = ZH12_CODES[mid];")
    lines.append("    if (v == cp) return ZH12_BITMAPS[mid];")
    lines.append("    if (v < cp) lo = mid + 1;")
    lines.append("    else hi = mid - 1;")
    lines.append("  }")
    lines.append("  return nullptr;")
    lines.append("}")
    lines.append("")

    OUT_PATH.write_text("\n".join(lines), encoding="utf-8")
    total_kb = (len(chars) * 20) / 1024.0
    print(f"[OK] Generated {OUT_PATH} ({len(chars)} chars, ~{total_kb:.1f} KB Flash)")


if __name__ == "__main__":
    main()
