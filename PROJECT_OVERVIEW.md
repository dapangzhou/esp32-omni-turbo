# ESP32 + Android L5 混合涡轮操控与自动化工坊 · 项目总览

> 生成时间：2026-12-17
> 仓库：`ESP32 项目开发`（主分支 `main`；当前最新改动位于 worktree `feat/mhxy-route-b`，详见「当前状态与待办」）

本项目把 **Android 真机**、**Mac 自动化引擎** 和 **ESP32-S3 双固件** 串成一套完整的个人自动化工作台：

- **Android 端**：常驻 `PhoneTurboServer.dex`（L5 内核），提供毫秒级控件定位、点击、滑动、输入、截屏。
- **Mac 端**：Go 单二进制 `phone-turbo`（CLI + MCP Server + 宏引擎 + 抖音守护），Python 语音守护 `voice-daemon`，以及基于 MaaFramework 的梦幻西游自动化（Route B）。
- **ESP32-S3 端**：`esp32-omni-idf`「小胖」独立语音助手（离线唤醒 / 片上对话 / BLE HID / 配网 / OTA）与 `esp32-omni` Arduino 全硬件工作台固件。

---

## 1. 总体架构

```text
                    ┌──────────────────────────── Mac ────────────────────────────┐
                    │                                                             │
 语音/按键 ─────────┤  voice-daemon（mlx-whisper 离线转写 + 意图路由 + LLM 兜底）      │
                    │        │  HTTP/脚本                                         │
                    │        ├──────────────► phone-turbo（Go CLI / MCP Server）   │
                    │        │                    │  ADB 5037 原生协议 / L5 19800     │
                    │        └──────────────► MaaFramework + Maa_MHXY_MG（tools/mhxy）│
                    │                             │  CustomController / 进程内识别   │
                    └─────────────────────────────┼───────────────────────────────┘
                                                  │ 无线 ADB / USB ADB（TCP 转发 19800）
┌──────────────────────── Android 手机 ───────────┼──────────────────────────────┐
│  PhoneTurboServer.dex（L5 常驻内核，app_process，零 APK）                         │
│    UI 控件树 / FIND / TAP / SWIPE / KEY / TEXT / SHOT / 截屏缩放                 │
│    前台应用：抖音、梦幻西游手游（原生横屏分辨率，不改 wm size）等                  │
└───────────────────────────────┬────────────────────────────────────────────────┘
                                │ BLE HID（绝对坐标触控笔 + 键盘 + 媒体键）
                    ┌───────────┴──────────── ESP32-S3 ────────────┐
                    │ esp32-omni-idf「小胖」v2.2.0-idf              │
                    │  ESP-IDF v5.5 / OLED / I2S / 离线唤醒 / TTS   │
                    │  BLE HID / WPA2 配网门户 / 双槽 OTA / /api/* │
                    ├───────────────────────────────────────────────┤
                    │ esp32-omni Arduino v1.2.0-omni 全硬件工作台    │
                    ├───────────────────────────────────────────────┤
                    │ shared/ 共享字库(3,811 字 12x12) / 硬件常量     │
                    └───────────────────────────────────────────────┘
```

---

## 2. 仓库目录

```text
ESP32 项目开发/
├── Makefile                  # 编译 / 测试 / 安装 / 基准 / MHXY 目标
├── README.md                 # 项目原始说明（基础功能与历史基准）
├── PROJECT_OVERVIEW.md       # 本文档：项目总览
├── LICENSE
├── device-server/            # Android 端 L5 常驻内核（Java → DEX）
│   ├── src/PhoneTurboServer.java   # 版本 2.2.0-L5
│   └── build.sh
├── host-cli/                 # Mac 端 Go 原生引擎（phone-turbo 2.0.0-L5）
│   ├── go.mod
│   ├── cmd/phone-turbo/      # CLI 入口
│   └── internal/
│       ├── adb/              # 原生 ADB Server 协议、App 缓存与安全校验
│       ├── device/           # L5 内核部署、帧协议 RPC、DEX 内嵌
│       ├── esp32/            # ESP32 快速探活与物理通道
│       ├── macro/            # L5 批处理宏
│       ├── douyin/           # 抖音纯浏览随机翻页守护
│       ├── mcpserver/        # MCP Server（JSON-RPC 2.0 over stdio）
│       └── omni/             # ESP32-Omni HTTP 控制客户端
├── tools/mhxy/               # 梦幻西游手游自动化（Route B/A，Python）
│   ├── config.py / tasks.py  # 配置、任务目录、选项/预设解析
│   ├── tuning.py             # 流水线延迟/轮询上限/重复延迟覆盖
│   ├── l5.py / backends.py / device.py
│   ├── native_view.py        # 原生横屏 → 1280×720 虚拟坐标映射
│   ├── controller.py         # MaaFramework CustomController
│   ├── runner.py             # MhxySession / CLI
│   ├── control.py            # 常驻控制服务（HTTP API + 任务队列）
│   ├── agent.py              # AgentBridge（AgentServer 子进程）
│   ├── assistant.py          # AutoAssistant 旁路自动战斗/跳过剧情
│   ├── shimen_fast.py        # 进程内师门识别
│   ├── fast_coordinate.py    # 进程内坐标稳定识别
│   ├── fast_bangpai.py       # 进程内帮派任务识别/黑名单
│   ├── fast_ocr.py           # 进程内 OCRNum / OCRVitality
│   ├── preflight.py          # L5 就绪检查 CLI
│   ├── bench.py              # L5 SHOT 延迟基准 CLI
│   ├── requirements.txt
│   ├── assets/               # 战斗/剧情模板截图
│   └── tests/                # 312 项 unittest（当前最新统计）
├── voice-daemon/             # Mac 语音助手守护
│   ├── voice_daemon.py
│   ├── skills.py             # 意图路由（手机/ESP32/抖音/梦幻）
│   ├── start.sh
│   └── test_skills.py        # 24 项测试（当前最新统计）
├── tests/
│   ├── regression.py         # 真机全量回归
│   └── benchmark.py          # 性能对比基准
├── esp32-omni-idf/           # 小胖 ESP-IDF 固件（v2.2.0-idf）
│   ├── main/                 # main / standalone_ai / audio / oled / ble / wifi / ota
│   ├── partitions.csv
│   └── build.sh
├── esp32-omni/               # Arduino 全硬件工作台（v1.2.0-omni）
│   ├── esp32_omni/
│   └── tools/gen_zh12_font.py
├── shared/                   # 双固件共享头文件（字库、引脚、配网常量）
├── docs/superpowers/         # 路线与实现计划文档
├── .superpowers/sdd/         # 各阶段 SDD 评审台账（本地）
├── models/                   # 本地离线语音模型（不随仓库分发）
├── dist/                     # 编译产物
├── android/ backups/ firmware/ screenshots/  # 本地资料/备份/归档
└── turbo/                    # v1 Python 兼容对照脚本
```

---

## 3. 核心模块说明

### 3.1 Android L5 内核（`device-server/`）

- 单文件 Java `PhoneTurboServer.java`，运行于 `app_process`，零 APK 安装；版本 **`2.2.0-L5`**。
- 监听抽象本地套接字 `localabstract:phone_turbo`，由 `adb forward` 映射至主机 `127.0.0.1:19800`，不暴露局域网端口。
- 常驻复用 `UiAutomation` 与 `InputManagerGlobal`，消除 `uiautomator dump` / `input` 的 JVM 冷启动。
- 支持命令：`PING` / `INFO` / `UI` / `FIND` / `TAP` / `TAP_TEXT` / `SWIPE` / `KEY` / `KEYDOWN` / `KEYUP` / `CHORD` / `TEXT` / `SHOT` / `QUIT` 等。
- 截屏 `SHOT maxSize quality`：机内缩放 + JPEG 压缩；默认保持原生全尺寸，主机可按需请求降采样。
- 横屏坐标 bounds 兼容旋转后物理尺寸（`inDisplayBounds`），Input 节点过滤也按旋转兼容。
- 安全：`KEY` 支持名称与原始 Android keycode 字符串；非法参数返回 JSON 错误。
- 组合键（`2.2.0-L5`）：`KEYDOWN`/`KEYUP` 维护按下键集合并计算修饰键 `metaState`（ALT/SHIFT/CTRL/META 左右键；`KEY` 同时携带当前 metaState）；`CHORD` 在单请求内按住修饰键→触发主键→逆序抬起（`CHORD\t57\t31` = Alt+C）；键码限制 0..300、最多 5 键。

### 3.2 Mac 端 Go 引擎（`host-cli/`，`phone-turbo 2.0.0-L5`）

- 自包含单二进制，通过 `//go:embed` 嵌入 `phone-turbo-server.dex`（`dist/` 与 `host-cli/internal/device/phone-turbo-server.dex` 需保持一致；当前已用最新构建刷新并在 `.gitignore` 中放行嵌入路径）。
- 直接实现 ADB Server `127.0.0.1:5037` 原生协议；缓存手机 App 的 `package -> Activity` 映射与无线 IP。
- 子包职责：`adb`（协议/缓存/包名校验）、`device`（L5 部署与二进制帧 RPC）、`esp32`（快速探活/物理通道）、`macro`（wait-text / tap-text-if / text 等宏）、`douyin`（自适应翻页仅浏览）、`mcpserver`（MCP stdio 服务）、`omni`（ESP32 控制）。
- 安全修复：`ResolveApp` fallback 与组件字符串都经过 `validatePackageName`/`validateComponent` 校验，阻止 `monkey -p`/`am start -n` shell 注入；`OpenApp` 前再次校验。
- 典型 CLI 命令：

```bash
phone-turbo status / reconnect / info
phone-turbo open <app|package> / ui / find <text> / tap-text <text>
phone-turbo tap <x> <y> / swipe <x1> <y1> <x2> <y2> [ms] / key home / text "..." / shot --out /tmp/s.jpg
phone-turbo macro "open soul; tap-text-if 跳过; wait-text 聊天 3.0; ui"
phone-turbo douyin --min-sec 3 --max-sec 10 --duration-sec 300
phone-turbo mcp
```

### 3.3 梦幻西游手游自动化（`tools/mhxy/`，Route B → Route A）

**基础架构**
- MaaFramework 5.16.1 + `third_party/Maa_MHXY_MG`（37 个任务入口、19 个带选项任务、4 个内置预设：队长日常 21 步 / 队员日常 18 步 / 其他 8 步 / 空 `all`）。
- `MhxyController` 是 `CustomController` 子类：截屏、点击、滑动、按键、文本、启停应用全部桥接到 `PhoneDevice` → L5/ESP32。
- `NativeViewAdapter`：软件内把原生横屏截图（如 2640×1216）缩到 1280×720 虚拟坐标，使用 `resource/notch` 宽屏 ROI 偏移，并把点击/滑动反算回原生分辨率；**全程不修改手机 `wm size`/`wm density`**。
- 会话 `MhxySession`：
  - 常驻复用 MaaFramework `Resource`/`Tasker`，Resource 只加载一次；
  - `tuning.py` 逐节点覆写 `pre_delay`/`post_delay`（未配置归零、显式上限 100ms，消除 `Default.post_delay:1000` 与隐性延迟）、`repeat_delay` 上限 100ms；约束师门空闲轮询 `max_hit=2000`；
  - 注册 5 个进程内识别：`FastShimenDecide`、`FastCoordinate`、`FastBangpaiDecide`、`FastOCRNum`、`FastOCRVitality`；并把原流水线中 `coordinate`/`bangpai_renwu_decide`/`OCRNum`/`OCRVitality` 节点映射到 `mhxy_*` 名称；
  - `AgentBridge` 启动第三方 `agent/main.py`（强制 `config/pip_config.json` 禁用 pip 安装，启动/握手失败自动清理子进程），供其他仍需 AgentServer 的自定义识别/动作使用；
  - `AutoAssistant` 旁路线程按 `capture_count`/`last_capture` 门控使用新帧，120ms 轮询缓存帧，自动点战斗攻击、召唤灵技能、跳过剧情确认。
- 任务选项/预设：
  - `tasks.py` 解析 `tasks/*.json` 的 `option`（`switch/select/input/checkbox`）与嵌套子选项；支持默认值/首项回退、递归占位符（整串占位保留 int 类型，空整型输入省略以保留节点默认值）、`verify` 校验、深合并；
  - `load_task_options`/`load_presets`/`resolve_preset` 支持任务目录、预设解析（`Captain`/`TeamMember`/`other`/`all`）；
  - 非字符串选项值严格抛 `ValueError`，HTTP 层转为 400。
- 进程内识别语义：
  - `FastShimenDecide`：复用 `argv.image` 直接 OCR 任务面板；打造类分支覆写 `dazao` 节点并执行；非打造点击“师门”任务框；2s 冷却防连点；连续 5 次未命中只清零计数（2026-12-17 真机确认同步 `run_task("打开大地图_69副本")` 兜底会因 `panduan_zhujiemian_ks` 按 BACK 死循环，已移除）；
  - 真实师门分支补充（`tuning.py` override，不改 `third_party`）：`师门任务-任务分支-购买召唤灵`（OCR 标题→点击“购买”按钮，等待 1.5s）→ `师门任务-任务分支-任务召唤灵选择`（OCR 标题→点击“上交”）；`师门任务-任务分支-抄本` 的 expected 追加 `心魔宝珠`；新分支插在对话/药店购买/单次点击等上游分支之前；
  - `FastCoordinate`：按 `argv.task_detail.task_id` 隔离历史，内存实现 `duration/count/window` 稳定判定（整秒时间戳、同秒覆盖，对齐上游 `PositionTracker`）；
  - `FastBangpaiDecide`：帮派任务黑名单（8/10 后仅 `蛇胆酒`）、放弃/重领、四堂关键词点击；
  - `FastOCRNum`（运镖活跃度阈值 50）与 `FastOCRVitality`（活力打工按百次点击）；
  - 所有进程内识别异常统一转非命中，避免破坏 MaaFramework 回调。
- 输入通道：`--input daemon`（L5，默认）/ `esp32`（`/api/hid`）/ `auto`（L5 失败回退 ESP32）；L5 重试只在发送前进行，发送成功后异常标记 `sent=True` 不重放；`AutoFallbackBackend` 对已发送错误不再回退，避免双点。
- 组合键与 Route A 离线修复（2026-12-18）：L5 `2.2.0-L5` 新增 `KEYDOWN`/`KEYUP`/`CHORD`（按下表按连接 owner+downTime，断连/`QUIT` 释放，重复键/越界中文校验，异常回滚与异常脱敏）；`l5.py`/`runner.py`/`preflight.py` 版本预检 `2.2.0-L5`；`chord.py` 严格校验的 `chord_keys()`/`ChordAction`（`mhxy_chord`），`tuning.py` 扫描全部 `resource/*/pipeline` 将上游 42 个修饰键组合 `ClickKey` 节点（`[57,x]`，福利签到/帮派签到/宝图/运镖/考古/家园/摆摊等）改写为 `action: Custom` + `mhxy_chord`（`[4,4]` 保留原语义，重名冲突显式报错）；`L5Client`/`PhoneDevice`/`NativeViewAdapter`/`MhxyController` 新增严格 `key_down`/`key_up`/`chord`；`FastOCRNum` 失败分支对齐上游恒命中（防运镖活力检查挂起）；`kejuxiangshi` AI 空配置自动回退普通答题；CLI `run --options` 与 HTTP `/start` 共用 options 解析；`MhxySession.open()` 注册动作。

**控制服务 HTTP API（`tools/mhxy/control.py`）**
- 写操作仅接受 `POST`（GET 返回 405 JSON + `Allow: POST`）：

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/health` | 存活检查（设置 token 时也豁免） |
| GET | `/tasks` | 任务列表 `[{"name","entry"}]`（保持兼容） |
| GET | `/catalog` | 任务描述/嵌套选项 schema（完整上游 option） |
| GET | `/presets` | 内置预设列表（名称/描述/步数） |
| GET | `/status` | `state/task/elapsed_ms/returncode/session_open/preset/preset_index/preset_total/results/log_tail` |
| POST | `/start?task=...&options=<urlencoded JSON>` | 启动单任务，可带选项覆盖 |
| POST | `/start_preset?name=...` | 顺序执行预设（`preset` 支持别名），首步失败即停 |
| POST | `/stop` | 请求停止当前任务/队列；超时进入 `stopping` 状态，稍后自动收敛 |

- 并发状态机：
  - 每次 launch 分配递增 `run_id`；watcher 在每次状态修改/结果追加/启动下一步前校验 run_id，旧 watcher 不能污染新任务；
  - `stop()` 首次加锁捕获 `(task, run_id, job)`；等待循环与超时转移都绑定 run_id/job，新任务不会被旧 stop 误标 `stopping`；
  - 任务完成先停 assistant，再发布 `idle`/`error`；
  - 会话 open/start 失败会清理活状态，HTTP 路由异常统一返回 JSON（ValueError→400，其他→500）。
- 可选鉴权：`serve_control` 读取 `MHXY_CONTROL_TOKEN`；非空时除 `/health` 外所有路由需 `X-MHXY-Token: <token>` 头或 `token` 查询参数（`hmac.compare_digest`），否则 401。
- 实测与诊断：
  - `python -m tools.mhxy.preflight`：读取 L5 `INFO`（awake/package/分辨率）评估游戏就绪；
  - `python -m tools.mhxy.bench --count 10 --max-sizes 0,1280`：真机 L5 `SHOT` 延迟基准；
  - `MHXY_SHOT_MAX_SIZE=1280` 可启用截图降采样（默认 0 原生全尺寸；坐标映射仍用原生尺寸，需真机 A/B 验证后再开启）。

**常用命令**

```bash
make mhxy-setup                       # 创建 venv 并克隆 third_party/Maa_MHXY_MG
make mhxy-test                        # 运行 tools/mhxy 全部测试（当前 312 项）
make mhxy-run TASK=shimen_renwu       # 单任务（中文名/入口/前缀均可）
make mhxy-serve MHXY_HOST=127.0.0.1   # 常驻控制服务 :19850（局域网可设 0.0.0.0 并配 token）
python -m tools.mhxy.preflight        # L5 就绪检查
python -m tools.mhxy.bench --count 10 --max-sizes 0,1280
```

**典型 API 调用**

```bash
# 启动师门（无选项）
curl -X POST "http://127.0.0.1:19850/start?task=shimen_renwu"
# 启动带选项任务（options 为 URL 编码 JSON）
curl -X POST --get --data-urlencode 'task=mijing_renwu' \
     --data-urlencode 'options={"海底秘境模式":"海底秘境","秘境-海底-结束关卡":"不提前退出"}' \
     "http://127.0.0.1:19850/start"
# 启动预设（队长/队员/其他）
curl -X POST "http://127.0.0.1:19850/start_preset?name=%E9%98%9F%E9%95%BF"
# 状态 / 停止
curl "http://127.0.0.1:19850/status"
curl -X POST "http://127.0.0.1:19850/stop"
# 启用 Token 时加： -H "X-MHXY-Token: $MHXY_CONTROL_TOKEN"
```

> 风险声明：梦幻自动化可能违反游戏用户协议，存在封号风险；仅用于本人账号学习测试，禁止多开工作室/交易牟利；不触碰锁屏、支付和安全保护。

### 3.4 ESP32-S3「小胖」ESP-IDF 固件（`esp32-omni-idf/`，`2.2.0-idf`）

- 片上离线唤醒（MultiNet7 自定义「小胖」唤醒词）+ 0ms 离线直达指令 + 独立云端对话链路（STT → SSE LLM → 片上离线 `esp_tts` 或云 TTS）。
- 音频/显示：ESP-SR AFE、Core0 环形流式播报、SSD1306 128×32 中文 OLED（共享 3,811 字 12×12 紧凑字库）、RGB、按键。
- 官方 `esp_hid` + NimBLE 复合 BLE HID：绝对坐标 Digitizer Pen 触控、标准键盘、Consumer 媒体键。
- Wi-Fi：5 组记忆自动切换 + **WPA2-SoftAP Captive Portal**（`ESP32-Omni-Setup`，默认密码 `xiaopang-omni`，`192.168.4.1`，密码常量在 `shared/hw_config_common.h`，部署前可改）+ 双 OTA 槽。
- 安全/健壮性：
  - `/api/ai` 配置：更改 `llm_url/stt_url/tts_url` 且未重新提交非空 key 时，清除旧 key 并持久化；OpenCode 复用 key 使用严格 HTTPS host 解析（拒绝 userinfo `@`、非数字/空端口、非法字符）；
  - `/api/mhxy`：校验 base URL（自动补 `http://`，拒绝空端口/非法主机/控制字符）；支持可选 `token` 存入 NVS `mhxy_token`（`cleartoken=1` 清除），更换 base 未提供新 token 会清除旧 token；
  - MHXY skill：`/start`、`/stop` 用 POST，`/status` 用 GET；10s 超时、8KB 响应缓冲、按 HTTP 状态码识别 409/错误；cJSON 解析状态（running/stopping/error/idle + 中文任务名），保留 `X-MHXY-Token` 头部；
  - 配网门户：WPA2 密码；配网页面逻辑未变。
- 构建/刷写：

```bash
./esp32-omni-idf/build.sh                 # 仅编译
./esp32-omni-idf/build.sh flash /dev/cu.usbmodem*   # 串口全量
./esp32-omni-idf/build.sh ota <设备IP>    # 无线 OTA
```

- 当前状态：ESP-IDF v5.5 构建通过；**新增安全改动尚未烧录到设备**（手机/ESP32 当前离线）。

### 3.5 Arduino 全硬件工作台固件（`esp32-omni/`，`v1.2.0-omni`）

- 面向 ESP32-S3-N16R8 的全硬件测试/工作台：OLED 中文/Emoji、异步流式音频、PTT、音频环回、配网门户、OTA、BLE HID、GPIO/ADC 等。
- 与 IDF 固件共享 `shared/hw_config_common.h` 的 AP 配置（WPA2 默认密码 `xiaopang-omni`）与 12×12 中文字库（`shared/font_zh12.h`，3,811 字，数据压缩为 501 行排版，生成器 `esp32-omni/tools/gen_zh12_font.py`，24 码点/行、12 字模/行可复现）。
- Arduino 编译通过（`arduino-cli`；未刷机）。

### 3.6 Mac 桌面语音守护（`voice-daemon/`）

- `mlx-whisper` 离线转写（`models/whisper-small-mlx` 本地保留，不入库）→ `skills.py` 意图路由 → 未命中走 OpenAI 兼容 LLM 兜底 → 分段推回 ESP32 播报。
- 手机操控 / ESP32 灯与音量 / 报时天气 / 抖音 / 梦幻西游等意图。
- 梦幻西游指令（最新）：
  - 停止：任意“停止/结束/取消/别挂”+ 任务名（如“停止师门任务”）或旧短语（“停止任务/停止自动任务/结束任务/别挂了”）；
  - 状态优先于启动：“帮我看下任务进度/自动师门任务进度”只查 `/status`，不触发启动；
  - 启动：开始/自动/运行/脚本/挂机 + 任务词（师门/抓鬼/宝图/帮派签到）；启动词不再包含“帮我”；
  - HTTP 超时 15s；仅 `rc==409` 判“运行中”；状态处理 running/stopping/error/非零返回码；显示中文任务名；
  - `_mhxy_http` 对 `/start`、`/stop` 使用 POST，`/status` GET；自动附加 `X-MHXY-Token`（来自 `MHXY_CONTROL_TOKEN`）。
- 测试：`python3 voice-daemon/test_skills.py`（21 项通过）。
- 启动：`voice-daemon/start.sh`（缺 mlx_whisper 时明确报错）。

---

## 4. 环境变量与配置

| 变量 / 配置 | 作用 |
|---|---|
| `PHONE_TURBO_BIN` | 覆盖 `phone-turbo` 可执行文件路径 |
| `ESP32_OMNI_HOST` | 覆盖 ESP32 主机名（默认读取 `~/.cache/phone-turbo/omni_host.txt`） |
| `MHXY_REPO` | 覆盖 `Maa_MHXY_MG` 仓库目录（默认 `third_party/Maa_MHXY_MG`） |
| `MHXY_CONTROL_TOKEN` | 控制服务可选 Token；voice-daemon 同步读取并发送 `X-MHXY-Token` |
| `MHXY_CONTROL_URL` | voice-daemon 访问控制服务地址（默认 `http://127.0.0.1:19850`） |
| `MHXY_SHOT_MAX_SIZE` | L5 截图降采样尺寸（默认 `0` 原生全尺寸；如 `1280` 仅截图缩放，坐标仍按原生映射） |
| `MHXY_DEBUG_LOG` | 设为 `1` 打开 MaaFramework 详细日志级别 |
| `OMNI_AP_SSID` / `OMNI_AP_PASS` | 共享配网 AP 名称/密码（`shared/hw_config_common.h`，默认 `ESP32-Omni-Setup` / `xiaopang-omni`） |
| `mhxy_base`（ESP32 NVS） | 控制服务基址（`/api/mhxy?base=...` 配置） |
| `mhxy_token`（ESP32 NVS） | 可选控制服务 Token（`/api/mhxy?...&token=...` 配置，`cleartoken=1` 清除） |

---

## 5. 构建、测试与常用命令

```bash
# Go CLI / DEX（需要 Android JDK d8 与 android.jar）
make dex                 # 构建 DEX 并复制到 host-cli/internal/device/phone-turbo-server.dex
make test                # 构建 DEX + go test -count=1 -v ./...
make cli                 # 编译 dist/phone-turbo
make install             # 符号链接到 ~/.local/bin/phone-turbo

# Python 工具
tools/mhxy/.venv/bin/python -m unittest discover -s tools/mhxy/tests -t .   # 当前 312 项
python3 voice-daemon/test_skills.py                                         # 当前 24 项
python3 tests/benchmark.py   # v1 vs v2-L5 基准（失败返回非零）
python3 tests/regression.py  # 真机回归（缺失硬件产物会 SkipCase）

# 固件
./esp32-omni-idf/build.sh [flash|ota]
# Arduino：arduino-cli compile --fqbn <esp32s3 board> esp32-omni/esp32_omni
# 字库：python3 esp32-omni/tools/gen_zh12_font.py（需要 Pillow 与 macOS STHeiti 字体）
```

**最近验证基线（最新 worktree）**
- `tools/mhxy`：312 项 unittest OK
- `voice-daemon`：24 项 unittest OK
- `host-cli`：`go test ./...` / `go vet ./...` 通过
- ESP-IDF / Arduino：均编译通过（IDF bin 0x231e50 bytes / Arduino 1,395,338 bytes）

---

## 6. 典型端到端流程

### 6.1 语音控制手机 / 梦幻
1. 用户对 ESP32 说“开始师门任务 / 停止师门任务 / 帮我看下任务进度”。
2. `voice-daemon` 或 ESP32 固件解析意图，请求 Mac 控制服务（`/start`、`/stop` 为 POST；`/status` 为 GET；有 Token 时自动携带）。
3. 控制服务确保 `MhxySession` 就绪（Resource/Tasker/Controller 只加载一次，后台预热），解析任务选项或预设覆盖，调用 `Tasker.post_task(entry, pipeline_override)`。
4. MaaFramework 通过 `MhxyController` → `NativeViewAdapter` → `PhoneDevice` → L5 内核（或 ESP32 HID）截屏/识别/点击；进程内自定义识别复用当前帧 OCR；`AutoAssistant` 并行处理战斗与跳过剧情。
5. 控制服务 watcher 按 `run_id` 维护队列/状态/结果并安全收尾；ESP32/语音播报中文状态。

### 6.2 ESP32 配网 / 独立对话
1. 首次无 Wi-Fi 时开启 **WPA2** SoftAP `ESP32-Omni-Setup`（默认密码 `xiaopang-omni`），连接后访问 `192.168.4.1` 配网。
2. 配网页面写入 Wi-Fi 记忆并通过 `/api/wifi` 连接；控制台可配置 STT/LLM/TTS（`/api/ai`）。
3. `safety`：更改服务 URL 未重填 key 会自动清除对应 key，避免旧 key 被发往新地址；OpenCode 域名严格校验。

---

## 7. 安全边界与已知限制

- **手机分辨率**：严禁因自动化修改 `wm size`/`wm density`；Route B 仅在软件中缩放虚拟坐标。
- **真机状态**：当前手机与 ESP32 离线，所有真机 smoke/延迟基准仍需手机上线后执行。
- **控制服务**：写操作 POST-only；Token 可选（`MHXY_CONTROL_TOKEN`），未设置时仅依赖网络隔离，应仅监听可信网络或配置 Token。
- **ESP32 固件**：
  - 配网 AP 已改 WPA2，但默认密码是编译期公开常量，部署前应修改；
  - 已新增可选全局 API Token 门禁（NVS `api_token`）：默认空=开放兼容；设置后所有 `/api/*`（含 `/api/ota`、`/api/hid`、`/api/ai`、`/api/mhxy`）校验 `X-API-Token` 头/`api_token` 参数，门户/Go CLI/voice/mhxy ESP32 通道均支持配对与自动附带；macOS/客户端可从 `phone-turbo omni token set <令牌>` 或 `ESP32_OMNI_TOKEN` 配置（缓存 `~/.cache/phone-turbo/omni_token.txt`，0600）；
  - 安全改动虽已通过编译，但**尚未烧录到设备**；需在手机/ESP32 在线时重新刷写或 OTA 验证。
- **梦幻识别**：
  - 上游 `ClickKey` 组合键（`[57,x]`）已由 `mhxy_chord`（L5 `CHORD` 单请求，`2.2.0-L5`）接管，42 个节点全覆盖且扫描全部资源目录；DEX/CLI 已重建（31720 B）但尚未刷机/真机验证；
  - Route A 审计遗留（待后续/上线确认）：AgentBridge 强依赖且运行期会写 `third_party` 状态文件（`agent/data/mnma_storage.json` 等）、三界奇缘依赖外网并写 `search_log.txt`、`start_android` 无对应 pipeline、`native_view` 默认对所有区服叠加 `resource/notch`、师门模式选项被 wrapper 强制新版覆盖；
  - 部分高阶任务依赖上游 AgentServer 自定义识别/动作（如邀请、AI 答题、表现识别等），AgentBridge 仍会启动第三方 AgentServer；
  - 任务选项/预设依赖上游 `Maa_MHXY_MG` 目录（未自动锁定上游 commit）。
- **DEX 可追踪性**：`.gitignore` 已放行 `host-cli/internal/device/phone-turbo-server.dex`，但当前 worktree 尚未 commit，提交时需显式 `git add` 该文件。

---

## 8. 当前状态与待办

**已落地（最新 worktree `feat/mhxy-route-b`，未合并/未提交）：**
- Route B/A 全链路：MaaFramework + L5 + ESP32、原生分辨率适配、进程内识别、任务选项/预设、预设队列、控制服务并发与停止竞态修复；
- 四路全仓审计与 F1–F6 修复；
- 安全批次 S1–S3：控制面 POST+Token、语音同步、固件 WPA2/key 防外泄/MHXY 客户端加固、仓库卫生；
- **固件全局 API Token 门禁（原待办 3）**：双固件 NVS `api_token`（空=保持开放兼容），设置后所有 `/api/*` 需 `X-API-Token` 头或 `api_token` 查询参数（恒定时间比较；401 返回 `auth_required` + `service:"esp32-omni"` 供探活）；`/api/token` 支持查询/设置/轮换/清除；双门户新增令牌卡片（localStorage 配对、设/清设备令牌、自动带头、401 提示）且 Arduino OTA/PCM 上传回调先鉴权再写入；Go `omni` 客户端/CLI（`phone-turbo omni token status|set|clear`，缓存 0600 或 `ESP32_OMNI_TOKEN` 覆盖）、`tools/mhxy` ESP32 通道、`voice-daemon` 直连均自动附带令牌并提示 401；
- 测试：mhxy 233 / voice 24 项 OK，Go 测试+vet 通过，双固件编译通过（IDF bin 0x231e50，Arduino 1,395,338 B）；独立审查 1 Critical（Arduino 需 collectHeaders 登记 X-API-Token）与 4 Minor 已修复复验；API Token 改动未刷机，手机/ESP32 仍离线。
- 真机师门首测与防复发修复（2026-12-17/18，worktree 未提交）：真机连接 `192.168.31.232:39487` + ESP32 `192.168.31.204`，`shimen_renwu` 完成（returncode 0）；补齐「购买召唤灵/任务召唤灵选择」分支、抄本 expected 添加 `心魔宝珠`、移除 `打开大地图_69副本` 同步兜底死循环；离线真实截图 Maa 集成验证点击落点正确；mhxy 234 项 OK；总结文档 `docs/superpowers/notes/2026-12-17-mhxy-shimen-run.md`。
- 组合键支持与多 agent 迭代（2026-12-18，worktree 未提交）：L5 `2.2.0-L5` 新增 `KEYDOWN`/`KEYUP`/`CHORD`（owner/downTime 归属、断连/`QUIT` 清理、异常回滚、中文错误脱敏）与版本预检；`chord.py` `ChordAction` 经 `tuning.py` 接管全部 `resource/*/pipeline` 42 个 `[57,x]` 组合节点（冲突显式报错）；Route A 离线修复：`FastOCRNum` 恒命中语义、`kejuxiangshi` AI 空配置回退、CLI `--options` 统一解析；3 轮审查/安全/审计/补测后 mhxy 312 项 OK（含真实 MaaFramework `打开摆摊`→`[57,29]`）、voice 24 项 OK、Go test/vet OK；DEX 31720 B（sha256 `7faa7c9316e2…`）与内嵌副本一致；未真机验证。

**待办：**
1. 手机上线后执行真机基准：`preflight`、`bench`、单任务 smoke 与 A/B 计时；验证 S1/S2 控制面/固件改动。
2. 烧录/OTA 最新固件（WPA2 配网、AI key 保护、MHXY POST/Token/状态解析、**API Token 门禁**）；部署新版 DEX（`2.2.0-L5`，31720 B）并验证组合键页面打开（Alt+C 宝图/Alt+B 帮派签到等）、`key_down`/`key_up`/`mhxy_chord`、多连接 owner 清理与版本预检提示。
3. 真机验证 API Token 门禁：`phone-turbo omni token set <令牌>` → 客户端自动带头成功；未带头 401；门户配对/OTA/清除；轮换与重启持久化（NVS/Preferences）。
4. Route A 阶段 2：单机日常系统逐个验收（签到领取类 → 宝图/帮派/运镖 → 考古/答题/任务链等），再进入组队/多开与高阶玩法；离线已修 FastOCRNum/科举 AI 回退/CLI 选项对齐/全资源组合键扫描，上线前待收敛 AgentServer 降级与 third_party 写入隔离、三界外网默认与超时、notch 开关。
5. 提交与合并：所有改动目前在工作区；需要时执行 commit / merge / push（并行修复代理未自动提交）。

---

## 9. 相关文档

- `README.md`：原始项目说明、性能基准与 MCP 工具清单
- `docs/superpowers/plans/2026-12-16-mhxy-route-b.md`：Route B 实施计划
- `docs/superpowers/plans/2026-12-17-mhxy-foundation.md`：Route A 底座计划（选项/预设/队列/基准）
- `docs/superpowers/plans/2026-12-17-mhxy-fast-custom.md`：进程内识别与预检计划
- `.superpowers/sdd/2026-12-17-*/progress.md`：各阶段评审/裁决/修复台账（本地工作区）
