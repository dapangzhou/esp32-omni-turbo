# ESP32 + Android L5 混合涡轮操控系统 (`phone-turbo 2.0.0-L5`)

一套结合 **手机端常驻原生内核（`PhoneTurboServer.dex`）**、**Mac 端 Go 原生单二进制引擎（`phone-turbo`）** 与 **ESP32-S3 蓝牙物理触控笔硬件层** 的双通道安卓真机操控与自动化工程。

## 1. 项目目录结构

```text
ESP32 项目开发/
├── Makefile                  # 一键编译 build / test / install / bench
├── device-server/            # 手机端常驻极速内核（Java -> DEX，23.8 KB，零 APK 安装）
│   ├── src/PhoneTurboServer.java
│   └── build.sh
├── host-cli/                 # Mac 端 Go 原生引擎（3.7 MB 自包含单二进制，内嵌 DEX）
│   ├── go.mod
│   ├── cmd/phone-turbo/main.go
│   └── internal/
│       ├── adb/              # 原生 ADB Server 5037 TCP 协议 + 亚秒级跨网段重连 + App 缓存
│       ├── device/           # PhoneTurboServer 自动部署、热连接复用与二进制帧 RPC
│       ├── esp32/            # ESP32-S3 Unix Socket 快速探活（100ms，不阻塞）与物理通道
│       ├── macro/            # L5 批处理宏（wait-text / wait-tap / tap-text-if / text / shot）
│       ├── douyin/           # 自适应分辨率 + 自动重连的抖音纯浏览随机翻页守护引擎
│       └── mcpserver/        # 标准 MCP Server（JSON-RPC 2.0 over stdio，15 工具长连接复用）
├── turbo/                    # 兼容层与历史对照脚本
│   ├── phone_turbo.py        # v1 Python 版本（保留作为基准对照与兜底）
│   └── douyin_scroll.py      # v2 升级版入口（优先委派 Go L5 引擎，移除硬编码 IP/坐标）
├── tests/
│   ├── regression.py         # 11 项全量真机回归测试（含 CLI、双引擎、宏、抖音与 MCP 联调）
│   └── benchmark.py          # v1 vs v2-L5 同机全链路对比压测脚本
├── esp32-omni-idf/           # ESP32-S3「小胖」独立语音助手固件（ESP-IDF v5.5，v2.2.0-idf）
│   ├── main/                 # 音频 SR / 独立 AI / 离线 TTS / OLED / BLE HID / Wi-Fi / HTTP 全栈
│   ├── partitions.csv        # model 4MB + voice_data 3MB + 双 OTA 槽 3.5MB×2
│   └── build.sh              # 编译 / 串口全量刷写 / 无线 OTA
├── esp32-omni/               # ESP32-S3 全硬件工作台固件（Arduino，v1.2.0-omni）
│   ├── esp32_omni/           # 主固件 + 音频引擎 / OLED 中文 / RGB / 按键 / BLE HID / 配网
│   └── tools/gen_zh12_font.py# 3,811 字 12x12 中文字库生成器（输出到 shared/）
├── shared/                   # 双固件共享头文件（字库 / 5x7 ASCII / 表情 / 硬件引脚）
├── voice-daemon/             # Mac 桌面语音守护进程（mlx-whisper 离线转写 + 意图路由 + LLM 兜底）
├── models/                   # 本地离线语音模型（whisper-small-mlx，仅本地保留）
├── dist/                     # 编译产物（phone-turbo + phone-turbo-server.dex）
├── android/                  # Manina AI 安卓端 APK（手机脱机独立模式）
├── backups/                  # ESP32-S3 原板 16MB 完整出厂备份（只读严禁修改）
├── firmware/                 # ESP32-S3 原厂固件与清单
└── screenshots/              # 历史验收截图归档
```

## 2. 核心架构优化亮点（基于实测痛点沉淀）

1. **手机端常驻 L5 内核（彻底消灭 JVM 冷启动）**
   - 原版每次 `uiautomator dump` / `input tap` 都需冷启 Android `app_process` JVM，且 `uiautomator` 强制等待动画空闲导致抖音 60fps 页 10 秒超时。
   - L5 内核常驻运行于 `app_process`（仅监听本地抽象套接字 `localabstract:phone_turbo`，零局域网端口暴露），复用已连接的 `UiAutomation` 与 `InputManagerGlobal`：
     - 原生 `findByText` 定位控件降至 **~15–20 ms**；
     - 可见子树剪枝（跳过 `!isVisibleToUser()`）使全屏 `ui` 提速 **15x–50x**，且抖音 60fps 页面秒返不超时；
     - `UiAutomation.takeScreenshot()` + 机内缩图 JPEG 直接吐回，免去 PNG 编码与 `sips` 子进程。
2. **Mac 端 Go 原生单二进制（~2 ms 冷启动 + 零 `adb` 子进程 fork）**
   - 直接讲本机 ADB Server `127.0.0.1:5037` 原生协议，并利用 `//go:embed` 将 `phone-turbo-server.dex` 内嵌进单个二进制；
   - 首次执行自动核对 SHA256 推送并拉起手机端内核，后续热路径直连 `127.0.0.1:19800`；
   - 本地持久化缓存手机全部可启动应用的 `package -> Activity` 映射与上次无线 IP。
3. **并发快速 `status` + 智能宏指令**
   - `status` 并发探测 ADB / L5 内核 / ESP32（ESP32 探活 350ms 超时即返回离线与修复指引，彻底告别 8 秒阻塞）；
   - 宏引擎新增 `wait-text`、`wait-tap`、`wait-gone`、`tap-text-if`、`text`（支持中文），用手机本地 35ms 高频轮询替代固定 `wait` 傻等。

## 3. 真机实测对比基准（2026-12-15，vivo V2419A / Android 17 / 无线 ADB）

> 口径：同台真机跨 Wi-Fi 无线 ADB（`192.168.2.112:5555`）端到端 CLI 命令耗时（中位数/实测值）；v1 为 Python + 每次冷启 `adb`/`uiautomator`，v2-L5 为 Go 原生单二进制 + 手机端常驻 `PhoneTurboServer.dex`。

| 测试项 | v1 (ms) | v2-L5 (ms) | 实测提速 | 提速主因 |
|---|---:|---:|---:|---|
| `status` 双通道探活 | 8,089 | **107** | **75.6x** | 三路并发 + ESP32 100ms 快速探活（免 8s 双重超时） |
| `find` 控件文字定位 | 4,195 | **62**（机内 5–9ms） | **67.7x** | 常驻 `UiAutomation` 原生 `findByText` |
| `ui` 抖音 60fps 视频页 | 5,831（此前多次 10s 超时） | **144** | **40.5x** | 零 `waitForIdle` + 可见子树剪枝 |
| `ui` 常规亮屏页面 | 3,292–4,679 | **20–68** | **48x–160x** | 消除 JVM 冷启动、写盘与 XML 解析 |
| `shot` 压缩 JPEG 截屏 | 2,200–3,254 | **127–241** | **13.5x–17.3x** | `UiAutomation` GPU 直截 + 机内缩图 JPEG（免 PNG 与 `sips`） |
| `open` 启动应用 | 288–740 | **73–83** | **3.5x–9.0x** | 持久化 Activity 缓存 + 原生 5037 协议单指令直发 |
| `key home` 系统按键 | 136 | **37**（机内 11ms） | **3.7x** | Go 2ms 启动 + `InputManagerGlobal` 零冷启 |
| `swipe 180ms` 滑动 | 377–729 | **227**（含 180ms 物理时长） | **1.7x–3.2x** | 协议额外开销由 197–549ms 压至 ~47ms（纯开销提速 4–11x） |
| `tap` 坐标点击 | 152 | **65** | **2.3x** | 消除 Python 启动 + `adb devices` + `input` JVM 冷启 |

## 4. 常用命令速查

```bash
# 编译、测试并安装到 ~/.local/bin/phone-turbo
make test && make install

# 1. 状态检查 / 换 Wi-Fi 亚秒级自动重连
phone-turbo status
phone-turbo reconnect

# 2. 毫秒级操控（默认走 L5 常驻内核；加 --esp32 切物理蓝牙笔；加 --adb 切标准 ADB）
phone-turbo open qq邮箱
phone-turbo find 未读
phone-turbo ui
phone-turbo tap-text 收件箱
phone-turbo text "你好，这是测试"
phone-turbo shot --out /tmp/screen.jpg

# 3. 单长连接智能宏（零傻等、条件跳广告、单步可混合 --esp32 防风控）
phone-turbo macro "open soul; tap-text-if 跳过; wait-text 聊天 3.0; ui"

# 4. 抖音纯浏览随机翻页（自适应分辨率、自动重连、无点赞无关注）
phone-turbo douyin --min-sec 3 --max-sec 10 --duration-sec 300

# 5. 运行全量回归测试（11 项真机+MCP）与性能对比基准
make regress
make bench

# 6. 启动标准 MCP Server（JSON-RPC 2.0 over stdio，已注册至 ~/.gemini/config/mcp_config.json）
phone-turbo mcp
```

### MCP Server 工具清单（共 33 个：25 个手机操控 + 8 个 ESP32-Omni 硬件，常驻复用 L5 长连接）

| 工具名 | 说明 |
|---|---|
| `phone_status` / `phone_reconnect` / `phone_info` | 并发双通道探活、亚秒级跨网段重连、毫秒级分辨率/亮屏/前台包名查询 |
| `phone_open_app` / `phone_ui` / `phone_find` | 缓存瞬开 App、可见子树剪枝读屏（抖音不超时）、~10 ms 原生关键词定位 |
| `phone_tap` / `phone_tap_text` / `phone_swipe` / `phone_key` / `phone_type_text` | 点击/文字点击/拟人滑动/按键/中英文输入（支持 `daemon`/`adb`/`esp32` 三引擎切换） |
| `phone_wait_text` / `phone_wait_gone` | 手机本地 35 ms 高频轮询等待控件出现/消失（告别固定 `sleep`） |
| `phone_screenshot` | 手机 GPU 直截，默认原生 1:1 分辨率 JPEG 68%（~100 KB，零坐标偏移） |
| `phone_macro` | 单次工具调用沿同一长连接连发多步宏，消除多轮大模型往返 |
| `phone_scroll_to` | 自动上滑滚动查找文字控件（可 `tap=true` 直接点击），长列表/设置项一键定位 |
| `phone_swipe_dir` | 方向滑动 `up/down/left/right`（可调 `scale` / `duration_ms`），免手算坐标 |
| `phone_tap_id` | 按 Android `resource-id` 定位并点击/长按控件（`hold_ms`） |
| `phone_open_url` | 用系统默认应用打开 http(s) URL 或 App deep link |
| `phone_logcat` | 拉取设备 logcat（行数 / 关键字过滤 / 清空），应用调试诊断 |
| `phone_wait_stable` | 轮询界面标签直到连续静止指定毫秒，等待动画/加载结束 |
| `phone_dismiss` | 自动尝试点击常见弹窗/广告/权限提示（跳过/关闭/我知道了/允许/同意等） |
| `phone_shell` | 设备原始 shell 命令直通（dumpsys / pm / settings / am 等，输出截断 64KB） |
| `phone_app_manage` | 应用管理：stop 强制停止 / clear 清除数据 / uninstall 卸载 / install 安装本地 APK |
| `phone_record_screen` | 设备录屏 N 秒并回传本地 MP4（可调时长/码率/输出路径） |
| `esp32_omni_status` | 读取 Flash/PSRAM/Wi-Fi/I2C/OLED/音频/RGB 灯/台灯/BLE HID/按键事件全量状态 |
| `esp32_omni_oled` | 控制 SSD1306 中文屏：标题/4 行文字/进度条/表情/仪表盘/开关/对比度/高度 |
| `esp32_omni_led` | 控制 WS2812 RGB 灯：solid / breathe / rainbow / blink / vu / off |
| `esp32_omni_speak` | Mac 本地 `say` 合成 16 kHz PCM 流式推送到 ESP32 喇叭播报 |
| `esp32_omni_audio` | 预设旋律/单音、音量、I2S 模式切换与麦克风实时 dB 采样 |
| `esp32_omni_record` | 用 INMP441 + 8 MB PSRAM 录制 16 kHz WAV 并保存到本地 |
| `esp32_omni_lamp` | 控制 GPIO18 外接灯/继电器开关与 PWM 亮度 |
| `esp32_omni_selftest` | 一键全硬件自检（I2C 扫表/OLED/RGB/喇叭/麦克风/台灯） |

## 4.1 梦幻西游手游自动化（方案 B：MaaFramework + L5 内核 + ESP32）

- 架构：Mac 上 `MaaFramework` 加载 `Maa_MHXY_MG` 的图像识别任务流水线；自研 `MhxyController`（`CustomController` 子类）把截屏/点击/启停桥接到手机 L5 内核（原生 `SHOT`、`TAP/SWIPE/KEY/TEXT`）。`NativeViewAdapter` 在软件内把手机原生横屏画面压成 1280×720 虚拟坐标，并把识别到的点击/滑动坐标反算回原生分辨率；叠加 `resource/notch` 宽屏 ROI 偏移，全程不修改手机 `wm size`/density。可选 `--input esp32|auto` 走 ESP32 `/api/hid` 物理触控，`--input daemon`（默认）走 L5 高速注入。
- 准备：梦幻西游手游官服（`com.netease.my` 或渠道包 `com.netease.my.vivo`）已安装并登录、进入游戏横屏主界面；资源仓库 `third_party/Maa_MHXY_MG` 已克隆（`make mhxy-setup`）。运行期间不修改手机系统分辨率。
- 常用命令：
  - `make mhxy-setup` / `make mhxy-test`
  - `make mhxy-run TASK=shimen_renwu`（任务名或中文名均可，`list` 查看全部）
  - `make mhxy-serve`（默认仅监听 `127.0.0.1`；手机 / ESP32 需局域网访问时用 `make mhxy-serve MHXY_HOST=0.0.0.0`，或 `python -m tools.mhxy.runner serve --host 0.0.0.0 --port 19850`）后在手机端或 voice-daemon 调用 `http://<MacIP>:19850/start?task=shimen_renwu`、`/stop`、`/status`、`/tasks`。控制服务无鉴权，仅在可信局域网使用。
  - 性能：控制服务常驻复用一个 MaaFramework 会话（模型/资源只加载一次，启动后后台预热），L5 客户端复用单条 TCP 长连接，任务/停止轮询间隔 10ms；`tuning.py` 把管线 pre/post_delay 压到 200ms、坐标稳定等待 15s→2s 并切到新版 `shimen_renwu_new` 流水线；`AutoAssistant` 旁路复用最近一帧缓存截图自动点战斗攻击/召唤灵技能/跳过剧情确认；`AgentBridge` 自动拉起 AgentServer（并压缩师门点击后的 7s 等待）。
  - voice-daemon：说“开始师门任务 / 开始抓鬼 / 任务进度 / 停止任务”；ESP32 小胖：`curl "http://<ESP32>:80/api/mhxy?base=http://<MacIP>:19850"` 后用同一语音指令触发。
- 风险：自动化可能违反游戏用户协议，存在封号风险；仅用于自己的账号学习测试，禁止多开工作室/交易牟利；不要触碰锁屏、支付与安全保护。

## 5. 小胖 ESP32-Omni-IDF 独立语音助手（v2.2.0-idf）与语音守护进程

同一块 ESP32-S3-N16R8（16MB Flash + 8MB OPI PSRAM）上另有两套固件：

- **`esp32-omni-idf/`（小胖，ESP-IDF v5.5，v2.2.0-idf）**：全栈独立语音助手。
  - 片上离线唤醒：MultiNet7 中文自定义唤醒「小胖 / 你好小胖」+ 13 条 0 ms 离线直达指令（开灯/关灯/报时/天气/彩虹灯/声控灯/呼吸灯/关彩灯/音量/静音/自检）；
  - 纯片上独立对话：OpenCode / 硅基流动 / OpenAI 兼容 STT → SSE 流式 LLM → 片上 `esp_tts` 离线中文播报（或云端 CosyVoice TTS），HTTPS Keep-Alive 复用 + 唤醒瞬间 TLS 预热 + WAV 8 kHz 裁剪压缩；
  - 音频/显示：ESP-SR AFE（VADNet1）单 I2S RX 采集、Core0 256 KB 环形流式播报（≤20 ms 硬打断）、8 MB PSRAM 录音；SSD1306 128x32 中文（3,811 字）+ 23 种动态 Emoji + 仪表盘 + 防烧屏休眠；
  - 官方 `esp_hid` + NimBLE 复合 BLE HID：Digitizer Pen 绝对坐标触控 + 标准键盘 + Consumer 媒体键，支持纯蓝牙脱机语音控手机（刷抖音/回桌面/切歌等）；
  - 5 组 Wi-Fi 记忆自动切换 + SoftAP Captive Portal 控制台（`192.168.4.1`）+ 双 4 MB 槽无线 OTA + 全套 `/api/*` REST（兼容 `phone-turbo omni` 与 MCP 工具）。
  - 刷写：`esp32-omni-idf/build.sh`（仅编译）、`./build.sh flash /dev/cu.xxx`（全量含 model/voice_data 分区）、`./build.sh ota <设备IP>`（无线 OTA）。
- **`esp32-omni/`（Arduino，v1.2.0-omni）**：全硬件工作台固件（OLED 中文/Emoji、异步流式音频、PTT、音频环回、配网、OTA、BLE HID、GPIO/ADC）。
- **`voice-daemon/`（Mac 桌面语音守护进程）**：常驻加载 `models/whisper-small-mlx`（mlx-whisper）离线转写中文，按 ESP32 按键/唤醒事件触发 → `skills.py` 意图路由（手机操控 / 灯与音量 / 报时天气 / 抖音 / 安全红线拦截）→ 未命中转 OpenAI 兼容多轮 LLM 兜底 → 分段推回 ESP32 播报（可随时打断）。
  - 启动：`voice-daemon/start.sh`；单测：`python3 voice-daemon/test_skills.py`（或 `make test-voice`）。

## 6. 安全与硬件边界

- `backups/esp32s3-n16r8-orig-backup-20261214.bin` 为原板 16MB 完整备份，严禁覆盖或删除；
- ESP32-S3 双 USB-C 口严禁同时接入双电源；
- 不绕过系统锁屏、应用锁、支付安全键盘或微信等系统级防录屏/防读取隐私保护；
- `douyin` 模式仅执行随机浏览上滑，绝不点赞、评论或关注。
