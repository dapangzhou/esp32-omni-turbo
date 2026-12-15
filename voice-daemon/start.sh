#!/usr/bin/env bash
# 本地化桌面语音交互守护进程启动脚本（自动使用 mlx-whisper 独立 Python 环境与纯离线模型）
# 用法：
#   ./start.sh                 前台常驻运行（按键对讲：长按 TOUCH 或双击 BOOT）
#   ./start.sh --vad-trigger   同时开启声控自动唤醒
#   ./start.sh --once          单次立即录音+识别+回复
#   ./start.sh --simulate "现在几点了"
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
MLX_PY="/Users/zhouzhongwei/.local/share/uv/tools/mlx-whisper/bin/python"
if [ ! -x "$MLX_PY" ]; then
    MLX_PY="$(head -n 1 "$(command -v mlx_whisper)" | sed 's/^#!//')"
fi

export PATH="/Users/zhouzhongwei/.local/bin:/Users/zhouzhongwei/Library/Android/sdk/platform-tools:/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin"
export HF_HUB_OFFLINE=1
if [ -f "$HOME/.config/phone-turbo/xiaopang.env" ]; then
    # shellcheck disable=SC1091
    source "$HOME/.config/phone-turbo/xiaopang.env"
fi
unset ALL_PROXY all_proxy HTTP_PROXY HTTPS_PROXY http_proxy https_proxy

exec "$MLX_PY" -u "$DIR/voice_daemon.py" "$@"
