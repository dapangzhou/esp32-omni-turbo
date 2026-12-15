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
├── dist/                     # 编译产物（phone-turbo + phone-turbo-server.dex）
├── android/                  # Manina AI 安卓端 APK（手机脱机独立模式）
├── backups/                  # ESP32-S3 原板 16MB 完整出厂备份（只读严禁修改）
├── firmware/                 # ESP32-S3 固件与清单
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

### MCP Server 工具清单（共 15 个，常驻复用 L5 长连接）

| 工具名 | 说明 |
|---|---|
| `phone_status` / `phone_reconnect` / `phone_info` | 并发双通道探活、亚秒级跨网段重连、毫秒级分辨率/亮屏/前台包名查询 |
| `phone_open_app` / `phone_ui` / `phone_find` | 缓存瞬开 App、可见子树剪枝读屏（抖音不超时）、~10 ms 原生关键词定位 |
| `phone_tap` / `phone_tap_text` / `phone_swipe` / `phone_key` / `phone_type_text` | 点击/文字点击/拟人滑动/按键/中英文输入（支持 `daemon`/`adb`/`esp32` 三引擎切换） |
| `phone_wait_text` / `phone_wait_gone` | 手机本地 35 ms 高频轮询等待控件出现/消失（告别固定 `sleep`） |
| `phone_screenshot` | 手机 GPU 直截，默认原生 1:1 分辨率 JPEG 68%（~100 KB，零坐标偏移） |
| `phone_macro` | 单次工具调用沿同一长连接连发多步宏，消除多轮大模型往返 |

## 5. 安全与硬件边界

- `backups/esp32s3-n16r8-orig-backup-20261214.bin` 为原板 16MB 完整备份，严禁覆盖或删除；
- ESP32-S3 双 USB-C 口严禁同时接入双电源；
- 不绕过系统锁屏、应用锁、支付安全键盘或微信等系统级防录屏/防读取隐私保护；
- `douyin` 模式仅执行随机浏览上滑，绝不点赞、评论或关注。
