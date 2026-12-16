#!/usr/bin/env bash
# 编译、串口全量刷写（含 model 唤醒词分区）或无线 OTA 升级 小胖 ESP32-Omni-IDF 固件
# 用法：
#   ./build.sh                        仅编译
#   ./build.sh flash [串口]           全量刷写（串口省略时自动探测 /dev/cu.usbmodem*）
#   ./build.sh ota [设备IP]           无线 OTA 升级（IP 省略时读取 phone-turbo 保存的地址）
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
unset ALL_PROXY all_proxy
source "$HOME/esp/esp-idf/export.sh" >/dev/null

cd "$DIR"
idf.py build

if [ "${1:-}" = "flash" ]; then
    PORT="${2:-}"
    if [ -z "$PORT" ]; then
        for p in /dev/cu.usbmodem* /dev/cu.wchusbserial* /dev/cu.usbserial*; do
            if [ -e "$p" ]; then PORT="$p"; break; fi
        done
    fi
    if [ -z "$PORT" ]; then
        echo "[ERR] 未检测到 ESP32 USB 串口，请插线或手动传入 /dev/cu.usbmodem*" >&2
        exit 1
    fi
    echo "[FLASH] Full flashing (bootloader + partitions + srmodels + app) to $PORT ..."
    idf.py -p "$PORT" -b 921600 flash
elif [ "${1:-}" = "ota" ]; then
    HOST="${2:-}"
    if [ -z "$HOST" ] && [ -f "$HOME/.cache/phone-turbo/omni_host.txt" ]; then
        HOST="$(tr -d '[:space:]' < "$HOME/.cache/phone-turbo/omni_host.txt")"
    fi
    HOST="${HOST:-esp32-omni.local}"
    echo "[OTA] Wireless OTA flashing esp32_omni_idf.bin to $HOST ..."
    phone-turbo omni --host "$HOST" ota "$DIR/build/esp32_omni_idf.bin"
fi
