#!/usr/bin/env bash
# 编译、串口全量刷写（含 model 唤醒词分区）或无线 OTA 升级 小胖 ESP32-Omni-IDF 固件
# 用法：
#   ./build.sh                        仅编译
#   ./build.sh flash /dev/cu.xxx      首次迁移刷写（自动写入 bootloader + partitions + srmodels.bin + app）
#   ./build.sh ota 192.168.31.204     已迁移后免插线无线 OTA 升级
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
unset ALL_PROXY all_proxy
source "$HOME/esp/esp-idf/export.sh" >/dev/null

cd "$DIR"
idf.py build

if [ "${1:-}" = "flash" ]; then
    PORT="${2:-/dev/cu.usbmodem5D4D0128391}"
    echo "[FLASH] Full flashing (bootloader + partitions + srmodels + app) to $PORT ..."
    idf.py -p "$PORT" -b 921600 flash
elif [ "${1:-}" = "ota" ]; then
    HOST="${2:-192.168.31.204}"
    echo "[OTA] Wireless OTA flashing esp32_omni_idf.bin to $HOST ..."
    phone-turbo omni --host "$HOST" ota "$DIR/build/esp32_omni_idf.bin"
fi
