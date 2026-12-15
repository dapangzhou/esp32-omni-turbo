#!/usr/bin/env bash
# 编译并可选刷写 ESP32-S3-N16R8 全硬件合体固件（16MB Flash + 8MB OPI PSRAM）
# 用法：
#   ./build.sh                 仅编译，输出到 esp32-omni/build/
#   ./build.sh /dev/cu.xxx     编译并刷写到指定 CH343 串口
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
SKETCH_DIR="$ROOT_DIR/esp32_omni"
OUT_DIR="$ROOT_DIR/build"
FQBN="esp32:esp32:esp32s3:USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio,FlashSize=16M,PSRAM=opi,PartitionScheme=app3M_fat9M_16MB,CPUFreq=240"

mkdir -p "$OUT_DIR"
echo "[BUILD] Compiling esp32_omni ($FQBN)..."
arduino-cli compile -b "$FQBN" --output-dir "$OUT_DIR" "$SKETCH_DIR"
ls -lh "$OUT_DIR"/*.bin

if [ $# -ge 1 ] && [ -n "$1" ]; then
    PORT="$1"
    if [ ! -e "$PORT" ]; then
        echo "[ERR] 串口不存在: $PORT" >&2
        exit 1
    fi
    echo "[FLASH] Uploading to $PORT ..."
    arduino-cli upload -b "$FQBN" -p "$PORT" --input-dir "$OUT_DIR" "$SKETCH_DIR"
    echo "[OK] 刷写完成！"
fi
