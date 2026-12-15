#!/usr/bin/env bash
# 编译手机端常驻极速内核 PhoneTurboServer.dex（支持 Android 8+ 至 Android 17）
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
SRC_FILE="$ROOT_DIR/device-server/src/PhoneTurboServer.java"
OUT_DIR="$ROOT_DIR/dist"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

# 自动定位 javac / d8 / android.jar
JAVAC="${JAVAC:-/Applications/Android Studio.app/Contents/jbr/Contents/Home/bin/javac}"
if [ ! -x "$JAVAC" ]; then
    JAVAC="$(command -v javac)"
fi

ANDROID_SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
D8="${D8:-$(ls -1 "$ANDROID_SDK"/build-tools/*/d8 2>/dev/null | sort -V | tail -n 1)}"
ANDROID_JAR="${ANDROID_JAR:-$(ls -1 "$ANDROID_SDK"/platforms/android-*/android.jar 2>/dev/null | sort -V | tail -n 1)}"

if [ ! -x "$D8" ] || [ ! -f "$ANDROID_JAR" ]; then
    echo "[ERR] 未找到 Android SDK d8 或 android.jar（检查 $ANDROID_SDK）" >&2
    exit 1
fi

mkdir -p "$OUT_DIR"
"$JAVAC" -encoding UTF-8 -source 11 -target 11 -cp "$ANDROID_JAR" -d "$TMP_DIR" "$SRC_FILE"
"$D8" --min-api 26 --release --lib "$ANDROID_JAR" --output "$TMP_DIR" "$TMP_DIR"/*.class

cp "$TMP_DIR/classes.dex" "$OUT_DIR/phone-turbo-server.dex"
SIZE="$(wc -c < "$OUT_DIR/phone-turbo-server.dex" | tr -d ' ')"
SHA="$(shasum -a 256 "$OUT_DIR/phone-turbo-server.dex" | awk '{print $1}')"
echo "[OK] 编译完成: $OUT_DIR/phone-turbo-server.dex (${SIZE} bytes, sha256=${SHA:0:12})"
