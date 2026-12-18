# ESP32 + Android L5 混合涡轮操控与自动化工坊 · 全项目总结

> 生成日期：2026-12-18
> 仓库：`ESP32 项目开发`（主分支 `main`；最新开发改动位于 worktree `esp32-mhxy-route-b`，分支 `feat/mhxy-route-b`，未提交）

---

## 1. 项目一句话

把 **Android 真机（L5 常驻内核）**、**Mac 自动化引擎（Go CLI + Python 语音/梦幻自动化 + MaaFramework）** 和 **ESP32-S3 双固件（ESP-IDF 独立语音助手 + Arduino 全硬件工作台）** 串成一套个人自动化工作台：手机毫秒级 UI 操控、梦幻西游手游自动化（Route B/A）、语音控制、桌面 ESP32 硬件控制与局域网 OTA。

```text
                    ┌──────────────────────────── Mac ────────────────────────────┐
                    │  voice-daemon（mlx-whisper 离线转写 + 意图路由 + LLM 兜底）      │
 语音/按键 ─────────┤        │  HTTP/脚本                                         │
                    │        ├──────────────► phone-turbo（Go CLI / MCP Server）   │
                    │        │                    │ ADB 5037 原生协议 / L5 19800     │
                    │        └──────────────► MaaFramework + Maa_MHXY_MG (tools/mhxy)│
                    │                             │ CustomController / 进程内识别   │
                    └─────────────────────────────┼───────────────────────────────┘
                                                  │ 无线 ADB / L5 TCP 转发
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
                    │ shared/ 共享字库(3,811 字 12×12) / 硬件常量 / 配网常量 │
                    └───────────────────────────────────────────────┘
```

---

## 2. 仓库目录

```text
ESP32 项目开发/
├── Makefile                  # 编译 / 测试 / 安装 / 基准 / MHXY 目标
├── README.md                 # 使用说明、基准、命令速查
├── PROJECT_OVERVIEW.md       # 项目总览（模块/命令/待办）
├── PROJECT_SUMMARY.md        # 本文档：全项目总结
├── device-server/            # Android L5 常驻内核（Java → DEX，2.2.0-L5）
├── host-cli/                 # Mac Go 引擎 phone-turbo 2.0.0-L5（CLI / MCP stdio）
│   └── internal/{adb,device,esp32,macro,douyin,mcpserver,omni}
├── tools/mhxy/               # 梦幻西游手游自动化（Python + MaaFramework 5.16.1）
│   ├── config.py / tasks.py / tuning.py / runner.py / control.py
│   ├── l5.py / backends.py / device.py / controller.py / native_view.py
│   ├── fast_*.py / shimen_fast.py / agent.py / assistant.py
│   ├── preflight.py / bench.py / requirements.txt
│   ├── assets/               # 战斗/剧情模板截图
│   └── tests/                # 312 项 unittest（当前基线）
├── voice-daemon/             # Mac 桌面语音守护（voice_daemon.py / skills.py / start.sh）
├── tests/                    # 真机回归 regression.py / 基准 benchmark.py
├── esp32-omni-idf/           # 小胖 ESP-IDF 固件（v2.2.0-idf）
├── esp32-omni/               # Arduino 全硬件工作台（v1.2.0-omni）
├── shared/                   # 双固件共享头（font_zh12.h 字库、hw_config_common.h）
├── docs/superpowers/         # 周期计划与实测笔记（plans/、notes/）
├── .superpowers/sdd/         # 各阶段评审/修复台账（本地）
├── models/ dist/ firmware/ screenshots/ android/ backups/ turbo/  # 本地产物与资料
└── third_party/Maa_MHXY_MG   # worktree 内加载的梦幻流水线资源仓库（不修改）
```

---

## 3. 核心模块与当前状态

### 3.1 Android L5 内核（`device-server/`）

- 单文件 Java `PhoneTurboServer.java`，`app_process` 常驻、零 APK；版本 **2.2.0-L5**。
- 监听 `localabstract:phone_turbo`，经 `adb forward` 映射 `127.0.0.1:19800`；不暴露局域网端口。
- 复用 `UiAutomation` 与 `InputManagerGlobal`，消除 `uiautomator dump`/`input` 的 JVM 冷启动。
- 命令：`PING / INFO / UI / FIND / TAP / TAP_TEXT / SWIPE / KEY / KEYDOWN / KEYUP / CHORD / TEXT / SHOT / QUIT`；截屏 `SHOT` 支持机内缩放 JPEG；`FIND` 原生 `findAccessibilityNodeInfosByText` 优先 + 可见子树剪枝；横屏坐标 `inDisplayBounds` 旋转兼容。
- 组合键（2.2.0-L5）：`KEYDOWN`/`KEYUP` 维护按下键集合与修饰键 `metaState`（`KEY` 同时携带当前 metaState）；`CHORD` 在单请求内按住修饰键→触发主键→逆序抬起（`CHORD\t57\t31` = Alt+C），键码 0..300、最多 5 键校验。
- 实测（README）：`find` ~62ms、常规 `ui` 20–68ms、`shot` 127–241ms、`tap` 65ms（相对 v1 提升 2–160×）。
- 嵌入 DEX：`host-cli/internal/device/phone-turbo-server.dex`（31720 B，sha256 `7faa7c9316e2…`；`dist/` 同步；`.gitignore` 已放行，提交时需 `git add`）；Go `ExpectedVersion` 已同步 `2.2.0-L5`。

### 3.2 Mac 端 Go 引擎 `phone-turbo`（`host-cli/`）

- 自包含单二进制，`//go:embed` 嵌入 DEX；直接实现 ADB Server 5037 原生协议，缓存手机 App `package→Activity` 与无线 IP。
- 子包：`adb`（协议/包名与组件注入校验）、`device`（L5 部署、二进制帧 RPC 与文件协议）、`esp32`（ESP32 探活/物理通道）、`macro`（wait-text/tap-text-if/text 等宏）、`douyin`（自适应翻页仅浏览）、`mcpserver`（JSON-RPC 2.0 over stdio，共 33 个工具）、`omni`（ESP32-Omni HTTP 控制）。
- 安全：`ResolveApp` fallback/组件校验阻止 `monkey -p`/`am start -n` shell 注入；`PhoneDevice.start_app/stop_app` 包名校验。
- 典型命令：
  ```bash
  phone-turbo status / reconnect / info
  phone-turbo open <app> / ui / find <text> / tap-text <text>
  phone-turbo tap x y / swipe ... / key home / text "..." / shot --out /tmp/s.jpg
  phone-turbo macro "open soul; tap-text-if 跳过; wait-text 聊天 3.0; ui"
  phone-turbo douyin --min-sec 3 --max-sec 10 --duration-sec 300
  phone-turbo omni [--host IP] [--token TOK] <status|oled|led|speak|wifi|ota|token ...>
  phone-turbo mcp
  ```

### 3.3 梦幻西游手游自动化（`tools/mhxy/`，Route B → Route A）

**架构与基础能力**
- MaaFramework 5.16.1 + `third_party/Maa_MHXY_MG`（37 任务入口、19 带选项任务、4 预设：队长 21 / 队员 18 / 其他 8 / 空 `all`）。
- `MhxyController`（`CustomController`）把截屏/点击/滑动/按键/文本/启动停止桥接到 `PhoneDevice` → L5（默认）或 ESP32 `/api/hid`（`--input daemon|esp32|auto`；发送成功后异常标记 `sent=True` 不重放不双点）。
- `NativeViewAdapter`：软件内把原生横屏（如 2640×1216）缩到 1280×720 虚拟坐标并反算点击/滑动；叠加 `resource/notch` 宽屏偏移；**全程不修改手机 `wm size`/`wm density`**。
- `MhxySession` 常驻复用 `Resource`/`Tasker`/`L5` 长连接；`tuning.py` 逐节点覆写 `pre_delay`/`post_delay`（上限 100ms，消除 `Default.post_delay:1000`）、钳制 `repeat_delay`、师门空闲轮询 `max_hit=2000`；注册 5 个进程内识别 `FastShimenDecide / FastCoordinate / FastBangpaiDecide / FastOCRNum / FastOCRVitality` 并把上游旧识别名映射到 `mhxy_*`。
- 选项/预设：`tasks.py` 解析 `tasks/*.json` 的 `option`（switch/select/input/checkbox + 递归嵌套）、占位符渲染、`verify`、深合并；`load_presets` 单遍解析 `_load_task_bundle`（29.39ms → 0.95ms，30.8×）；支持 `Captain/TeamMember/other/all` 预设解析。
- 组合键与多 agent 迭代（2026-12-18，`2.2.0-L5` + `mhxy_chord`）：L5 新增 `KEYDOWN`/`KEYUP`/`CHORD`（按下表按连接 owner+downTime 记录，断连/`QUIT` 自动补 UP，重复键/越界/重复键中文校验，异常回滚，通用异常脱敏）；`l5.py`/`runner.py`/`preflight.py` 做 `2.2.0-L5` 版本预检（旧内核明确报错）；`chord.py` 提供严格校验的 `chord_keys()`/`ChordAction`，`tuning.py` 扫描全部 `resource/*/pipeline` 将上游 42 个修饰键组合 `ClickKey` 节点（`[57,x]`，福利签到/帮派签到/宝图/运镖/考古/家园/摆摊等导航）改写为 `action: Custom` + `mhxy_chord`（`[4,4]` 保留原语义，重名冲突显式报错）；`L5Client`/`PhoneDevice`/`NativeViewAdapter`/`MhxyController` 新增严格 `key_down`/`key_up`/`chord`，`MhxySession.open()` 注册动作；Route A 离线修复：`FastOCRNum` 失败分支对齐上游恒命中（`box=(0,0,0,0)`，防运镖活力检查节点重试挂起）、`kejuxiangshi` AI 空配置自动回退普通答题（默认与队长/队员预设）、CLI `run --options '<JSON>'` 与 HTTP `/start` 共用 `parse_options_json`/`build_pipeline_override`。
- 辅助：`AgentBridge` 启动第三方 AgentServer（强制禁用 pip 安装，启动/握手失败自动清理）；`AutoAssistant` 旁路缓存帧自动点战斗攻击/召唤灵技能/跳过剧情；`preflight.py` L5 就绪检查；`bench.py` SHOT 延迟基准。
- 真实师门补强（2026-12-17/18）：
  - 新增「购买召唤灵」「任务召唤灵选择（上交）」两条 override 分支（OCR 标题→点按钮，实测坐标），插在对话/药店购买/单次点击等上游分支之前；
  - `师门任务-任务分支-抄本` expected 追加「心魔宝珠」；
  - 移除 `FastShimenDecide` 连续 5 次 miss 同步 `run_task("打开大地图_69副本")` 的兜底（真机会在 `panduan_zhujiemian_ks` 按 BACK 死循环），改为只清零计数；
  - 真机 `shimen_renwu` 完成（`returncode:0`，收尾 38s）；离线真实截图验证新分支点击落点；总结见 `docs/superpowers/notes/2026-12-17-mhxy-shimen-run.md`。

**控制服务 HTTP API（`control.py`，默认 `127.0.0.1:19850`）**
- 写操作仅 POST（GET→405 JSON + `Allow: POST`）：`/start?task=...&options=<urlencoded JSON>`、`/start_preset?name=...`、`/stop`；只读 GET：`/health`、`/tasks`、`/catalog`、`/presets`、`/status`。
- 可选 Token：`MHXY_CONTROL_TOKEN`；配置后除 `/health` 外均需 `X-MHXY-Token` 头或 `token` 参数（恒时间比较，401）；voice-daemon / ESP32 自动携带。
- 并发状态机：run_id 代际校验、`stopping` 状态、`stop()` 绑定 run_id/job、watcher 先停 assistant 再发布 idle/error、失败清理与 JSON 错误。

**常用命令**
```bash
make mhxy-setup       # venv + 克隆 Maa_MHXY_MG
make mhxy-test        # 312 项 unittest
make mhxy-run TASK=shimen_renwu
make mhxy-serve MHXY_HOST=127.0.0.1   # 控制服务 :19850
python -m tools.mhxy.preflight        # 就绪检查
python -m tools.mhxy.bench --count 10 --max-sizes 0,1280
```

### 3.4 ESP32-IDF「小胖」固件（`esp32-omni-idf/`，v2.2.0-idf）

- 片上离线唤醒（MultiNet7「小胖 / 你好小胖」+ 13 条 0ms 离线直达指令）、独立云对话（STT → SSE LLM → 离线 `esp_tts` 或云 TTS）、ESP-SR AFE、OLED 128×32 中文（3811 字，脏页差量刷新）、WS2812/GPIO 灯、4 路按键、NimBLE + 官方 `esp_hid` BLE HID（绝对坐标笔/键盘/媒体键）。
- Wi-Fi：5 组记忆自动切换 + **WPA2 SoftAP Captive Portal**（`ESP32-Omni-Setup` / 默认密码 `xiaopang-omni` / `192.168.4.1`）+ 双 4MB 槽 OTA。
- 安全加固：`/api/ai` 改 URL 未重填 key 自动清除旧 key + OpenCode 严格 HTTPS host 校验；`/api/mhxy` base 校验 + 可选 NVS `mhxy_token`（改 base 清旧 token）；**全局 API Token 门禁**（见 3.7）。
- 构建：`./esp32-omni-idf/build.sh [flash|ota <IP>]`；当前 IDF bin `0x231e50` (37% 余量)，未刷机（手机/ESP32 曾离线；需真机验证）。

### 3.5 Arduino 全硬件工作台（`esp32-omni/`，v1.2.0-omni）

- 面向 ESP32-S3-N16R8：OLED 中文/Emoji、异步流式音频（1MB PSRAM 环）、PTT、环回、配网、OTA、BLE HID、GPIO/ADC、串口 CLI。
- 与 IDF 共享 `shared/hw_config_common.h`（WPA2 AP 密码）与 12×12 字库 `shared/font_zh12.h`（生成器 `esp32-omni/tools/gen_zh12_font.py`）。
- 同步支持 NVS `api_token` 全局 `/api/*` 鉴权 + `/api/token` 管理 + 控制台配对；OTA/PCM 上传回调在落盘/写缓冲前先鉴权；`server.collectHeaders` 登记 `X-API-Token`。
- 编译通过（1,395,338 B，44%）。

### 3.6 Mac 桌面语音守护（`voice-daemon/`）

- `mlx-whisper` 离线转写（`models/whisper-small-mlx` 本地、不入库）→ `skills.py` 意图路由（手机操控 / ESP32 灯与音量 / 报时天气 / 抖音 / 梦幻西游指令）→ 未命中 OpenAI 兼容 LLM 兜底 → 分段流式推回 ESP32 播报（`DirectLanHttp` Keep-Alive）；
- 梦幻指令：启动（开始/自动/运行+任务词）、状态优先于启动（任务进度只查 `/status`）、停止（停止+任务词/旧短语）；`_mhxy_http` 15s、POST start/stop、GET status、自动 `X-MHXY-Token`、409 判运行中；
- ESP32 API Token：`skills.py`/`voice_daemon.py` 自动读取 `ESP32_OMNI_TOKEN` 或缓存文件并附带 `X-API-Token`，401 给出配置提示；
- 测试：`python3 voice-daemon/test_skills.py` → 24 项通过；启动 `voice-daemon/start.sh`。

### 3.7 固件全局 API Token 门禁（2026-12-17 新增，未刷机）

- 双固件 NVS/Preferences `api_token`：空 = 保持开放兼容；设置后所有 `/api/*`（含 `/api/ota`、`/api/hid`、`/api/ai`、`/api/mhxy`）校验 `X-API-Token` 头或 `api_token` 查询参数（恒定时间比较；401 返回 `{"ok":false,"error":"unauthorized","auth_required":true,"service":"esp32-omni"}`，保留局域网探活识别）。
- `/api/token`：GET 查 `has_token`；POST `?value=<8~64 位可见 ASCII>` 设置/轮换；POST `?clear=1` 清除（已启用时需先通过当前令牌鉴权）。
- 双门户新增「API 访问令牌」卡片（localStorage 配对、设为/清除设备令牌），所有 fetch 经 `apiFetch` 自动带头，OTA XHR 带头，401 提示配对；Arduino `collectHeaders` 修复。
- 客户端：`phone-turbo omni token status|set <令牌>|clear`（缓存 `~/.cache/phone-turbo/omni_token.txt` 0600，或 `ESP32_OMNI_TOKEN` 覆盖）；`tools/mhxy` ESP32 通道与 `voice-daemon` 直连同步支持。
- 验证：mhxy 234 / voice 24 / Go 测试 + vet / 双固件编译全过；独立审查 1 Critical + 4 Minor 已修复；真机刷写与配对尚未验证。

---

## 4. 环境变量与配置速查

| 变量 / 配置 | 作用 |
|---|---|
| `PHONE_TURBO_BIN` | 覆盖 `phone-turbo` 二进制路径 |
| `ESP32_OMNI_HOST` | 覆盖 ESP32 主机（默认读 `~/.cache/phone-turbo/omni_host.txt`） |
| `ESP32_OMNI_TOKEN` | ESP32 API Token（默认读 `~/.cache/phone-turbo/omni_token.txt`） |
| `MHXY_REPO` | 覆盖 `Maa_MHXY_MG` 目录（默认 `third_party/Maa_MHXY_MG`） |
| `MHXY_CONTROL_TOKEN` | 控制服务可选 Token（voice 自动发送 `X-MHXY-Token`） |
| `MHXY_CONTROL_URL` | voice 访问控制服务地址（默认 `http://127.0.0.1:19850`） |
| `MHXY_SHOT_MAX_SIZE` | L5 截图降采样（默认 `0` 原生；如 `1280` 仅降采样，需真机 A/B） |
| `MHXY_DEBUG_LOG=1` | 打开 MaaFramework Info 日志 |
| `OMNI_AP_SSID` / `OMNI_AP_PASS` | 共享配网 AP 名/密码（`shared/hw_config_common.h`） |
| NVS `mhxy_base` / `mhxy_token` | ESP32 保存的 MHXY 控制服务地址/Token（`/api/mhxy?base=&token=`） |
| NVS `api_token` | 双固件全局 API Token（空=开放；设置后所有 `/api/*` 鉴权） |

---

## 5. 构建、测试与当前验证基线

```bash
make dex / make test / make cli / make install     # Go + DEX
make mhxy-test                                     # tools/mhxy 312 项
python3 voice-daemon/test_skills.py                # voice 24 项
python3 tests/benchmark.py                         # v1 vs v2-L5 基准
python3 tests/regression.py                        # 真机回归
./esp32-omni-idf/build.sh [flash|ota]              # IDF 固件
./esp32-omni/build.sh [port]                       # Arduino 固件
python3 esp32-omni/tools/gen_zh12_font.py          # 字库生成（Pillow+STHeiti）
```

**最近验证基线（worktree `feat/mhxy-route-b`）**
- `tools/mhxy`：312 项 unittest OK
- `voice-daemon`：24 项 unittest OK
- `host-cli`：`go test -count=1 ./...`、`go vet ./...` 通过；DEX/CLI 已按 `2.2.0-L5` 重建（bin 31720 B，sha256 `7faa7c9316e2…`）
- ESP-IDF：构建完成（`esp32_omni_idf.bin` 0x231e50 B）；Arduino：编译通过（1,395,338 B）
- 真机（2026-12-17）：手机 `192.168.31.232:39487`（vivo V2419A，官方vivo渠道服）+ ESP32 `192.168.31.204` 在线；`shimen_renwu` 完成 `returncode:0`

---

## 6. 近期关键变更时间线

| 时间 | 内容 |
|---|---|
| 2026-12-15 | v1 → v2-L5 基线：Go 原生 ADB + 常驻 DEX + 并发 status/宏/抖音 |
| 2026-12-16 | Route B（MaaFramework + CustomController + 原生分辨率适配无 wm size + 语音指令） |
| 2026-12-17 | Route A 底座：选项/预设/队列、进程内识别 5 个、bench/preflight；四路审计 F1–F6；安全批次 S1（POST+Token）/S2（WPA2、AI key/MHXY 防外泄）/S3（仓库卫生）；固件全局 API Token 门禁；`load_presets` 单遍解析优化（30.8×） |
| 2026-12-17/18 | 真机首次师门实测：完成 2/10→10/10（`returncode:0`）；补齐购买召唤灵/任务召唤灵选择/心魔宝珠分支，移除打开大地图兜底死循环；写总结文档与台账 |
| 2026-12-18 | 多 agent 迭代：L5 `2.2.0-L5` 组合键（`KEYDOWN`/`KEYUP`/`CHORD`+owner/回滚/错误脱敏）+ 版本预检；`mhxy_chord` 接管 42 个 `[57,x]` 节点（全资源扫描+冲突检测）；Route A 离线修复（`FastOCRNum` 恒命中、`kejuxiangshi` AI 空配置回退、CLI `--options` 统一）；3 轮审查/安全/审计/补测后：mhxy 312 项、voice 24 项、Go test+vet 通过；DEX 31720 B（未真机验证） |

---

## 7. 安全边界与已知限制

- **分辨率**：严禁自动化修改 `wm size`/`wm density`；Route B 仅软件缩放虚拟坐标。
- **手机/ESP32 状态**：当前测试时曾在结束/隔夜后休眠；手机无线 ADB 地址会变化，用 `adb mdns services` 找 `_adb-tls-connect._tcp` 重连。
- **控制服务**：写操作 POST-only；Token 可选，未设置时仅依赖网络隔离，仅监听可信网络或配 `MHXY_CONTROL_TOKEN`。
- **ESP32 固件**：
  - 配网 AP 已 WPA2，但默认密码 `xiaopang-omni` 为编译期公开常量，部署前应修改；
  - **API Token 门禁默认未启用（空=开放）**；设置后门户/CLI/voice/mhxy 均需配对；Arduino `collectHeaders` 已修复；
  - 安全改动已通过编译但**尚未烧录/OTA 到设备**；需真机验证 API Token、WPA2、AI key 清理、MHXY POST/Token。
- **梦幻识别**：
  - 上游 `ClickKey` 组合键（`[57,x]`）改由 `mhxy_chord`（L5 `CHORD` 单请求）执行，42 个节点已覆盖且扫描全部资源目录，但需刷入 `2.2.0-L5` 新 DEX 后真机验证；
  - Route A 审计遗留：AgentBridge 强依赖且运行期会写第三方目录（`agent/data/mnma_storage.json` 等）、三界奇缘依赖外网并写 `search_log.txt`、`start_android` 仅任务文件无对应 pipeline、`native_view` 默认对所有区服叠加 `resource/notch`、师门模式选项被 wrapper 强制新版覆盖；需上线后逐个确认/收敛；
  - 上游 AgentServer 自定义识别/动作（邀请、AI 答题、表现识别等）仍经 `AgentBridge` 启动第三方；
  - 任务选项/预设依赖上游 `Maa_MHXY_MG`，未 lock commit；
  - 自动化可能违反游戏用户协议，存在封号风险；仅本人学习测试，禁止多开/交易牟利，不触碰锁屏/支付/安全保护。
- **代码/提交**：所有最新改动位于 worktree `feat/mhxy-route-b`（66 个变更/新增文件，未提交）；嵌入 DEX 需显式 `git add`；主工作区 `PROJECT_OVERVIEW.md`、`PROJECT_SUMMARY.md`、`docs/superpowers/notes/` 为未提交文档变更。
- **前端/资产**：离线语音模型在 `models/` 不随仓库分发；`backups/` 原板 16MB 备份严禁覆盖删除；ESP32 双 USB-C 严禁同时双电源。

---

## 8. 待办 / 下一步

1. **真机验证 API Token 门禁**（刷机后）：`phone-turbo omni token set <令牌>` → 客户端自动带头成功；无头 401；门户配对/OTA/清除；轮换与重启持久化（NVS/Preferences）。
2. **烧录/OTA 双固件**：WPA2 配网、AI key 保护、MHXY POST/Token/状态解析、API Token 门禁；部署新版 DEX（`2.2.0-L5`，31720 B）并验证组合键页面打开（Alt+C 宝图/Alt+B 帮派签到等）、`key_down`/`key_up`/`mhxy_chord`、多连接 owner 清理与版本预检。
3. **真机基准**：手机在线后跑 `preflight`、`bench`、单任务 smoke 与 A/B 计时；重跑师门验证新分支（购买召唤灵/上交/心魔宝珠）自动完成全程。
4. **Route A 阶段 2**：单机日常系统逐个验收（签到领取 → 宝图/帮派/运镖 → 考古/答题/任务链等），再进入组队/多开与高阶玩法；离线已修 `FastOCRNum` 恒命中/科举 AI 空配置回退/CLI 选项对齐/全资源组合键扫描，按 `docs/superpowers/notes/` 模式补 override 分支；上线前待收敛 AgentServer 降级与 third_party 写入隔离、三界外网超时/默认、notch 开关。
5. **提交与合并**：需要时执行 commit / merge / push（当前未提交，并行会话未自动提交）。

---

## 9. 相关文档

- `README.md`：命令速查、实测基准、MCP 工具清单、安全边界
- `PROJECT_OVERVIEW.md`：架构、模块、命令、待办总览
- `docs/superpowers/plans/2026-12-16-mhxy-route-b.md`、`2026-12-17-mhxy-foundation.md`、`2026-12-17-mhxy-fast-custom.md`
- `docs/superpowers/notes/2026-12-17-mhxy-shimen-run.md`：真机师门实测总结与次日防复发
- `.superpowers/sdd/2026-12-17-audit-fixes/progress.md`、`2026-12-17-security-wave/progress.md`、`2026-12-18-shimen-run-fixes/progress.md`：阶段台账（worktree 内）
- `tools/mhxy/`、`voice-daemon/`、`host-cli/`、`esp32-omni-idf/`、`esp32-omni/` 源码与测试
