# 2026-12-17 梦幻西游师门任务真机实测总结

> 目标：记录当天师门任务遇到的问题、现场处理、已落地的防复发修复，确保次日师门任务不再复现。

## 1. 结果与设备环境

- **任务结果**：`shimen_renwu` 从 2/10 跑到 10/10，控制服务返回 `returncode: 0`、`results: [{"name":"shimen_renwu","entry":"shimen_renwu","ok":true,"elapsed_ms":38016}]`。
- **手机**：vivo V2419A（`com.netease.my.vivo` 梦幻西游手游官服 vivo 渠道）。
  - 旧无线 ADB 地址 `192.168.31.237:34723` 已失效；通过 `adb mdns services` 发现新地址 `192.168.31.232:39487` 后 `adb connect` 成功。
- **ESP32-S3 小胖**：`192.168.31.204` 在线，`/api/status` 正常，BLE HID 已连接手机。
- **L5 内核**：`2.1.0-L5`，`preflight` 通过（前台 `com.netease.my.vivo`、亮屏、原生 1216×2640）。
- **控制服务**：`127.0.0.1:19850`，入口 `shimen_renwu`。

## 2. 当天出现的 3 个问题与现场处理

| 环节 | 现象 | 当时处理 |
|---|---|---|
| 3/10 寻物「去弄一只野猪给乌巢禅师(拥有0/1)」 | 点击任务后自动寻路并弹出「购买召唤灵」商店；上游 `shimen_renwu_new` 状态机无该分支，任务栏被遮挡后 `FastShimenDecide` 连续 5 次 miss，触发兜底 | 手动点「购买」（6,000 银币）→ 自动回到 NPC → 弹「任务召唤灵选择」→ 点「上交」 |
| 10/10「找师父接受最后的考核」 | 右侧弹出「心魔宝珠 → 使用」物品面板；上游 `师门任务-任务分支-抄本` 的 OCR expected 只有 `雷音法册/笔墨纸砚/秘术镜/狮驼`，不含「心魔宝珠」 | 手动点「使用」，获得 9900 奖励 |
| 兜底死循环 | `FastShimenDecide` 连续 5 次 miss 后同步 `run_task("打开大地图_69副本")`：按 `[57,41]` 打开世界地图后，`panduan_zhujiemian_ks`（inverse 模板匹配）反复 `ClickKey BACK`，并且 JumpBack 原地循环，锁死整个任务，只能 `POST /stop` | 停止任务，`KEY esc` 关闭地图后重新下发任务继续 |

附带发现：
- 无线 ADB 的 IP/端口会变化，不能依赖缓存地址，需要用 mDNS 重新发现。
- `师门-间隔3秒-最大10分钟` 的 `pre_delay` 被 `tuning` 钳到 100ms，200 次命中周期从 10 分钟缩到约 20 秒，也是频繁落入 `panduan_zhujiemian` 兜底的诱因（保留该加速；通过补全分支 + 移除危险同步兜底解决）。

## 3. 已落地的防复发修复（worktree `esp32-mhxy-route-b`，未提交）

- `tools/mhxy/tuning.py`
  - 新增 `师门任务-任务分支-购买召唤灵`：OCR 标题「购买召唤灵」，ROI `[400,0,480,90]` → 下一步 `师门任务-任务分支-购买召唤灵-点击`：OCR「购买」，ROI `[860,580,180,120]`，点击 `target [924,624,77,41]`，`post_delay=1500ms` 防重复购买。
  - 新增 `师门任务-任务分支-任务召唤灵选择`：OCR「任务召唤灵选择」，ROI `[400,50,500,100]` → 下一步 `师门任务-任务分支-任务召唤灵选择-上交`：OCR「上交」，ROI `[720,530,220,110]`，点击 `target [786,566,54,37]`。
  - 两个新分支以 `[JumpBack]` 插入 `师门-进行中状态机-v2` 的 next 列表头部，优先于对话/药店购买/单次点击等上游分支；通过 `override_pipeline` 注入，不修改 `third_party/Maa_MHXY_MG`。
  - `师门任务-任务分支-抄本` 的 `expected` 自动追加「心魔宝珠」（已存在则不重复）。
- `tools/mhxy/shimen_fast.py`
  - 删除 `_BACK_TO_MAIN_ENTRY` 和同步 `context.run_task("打开大地图_69副本")`；连续 5 次 miss 只清零计数，不再触发阻塞子任务与 BACK 死循环。

## 4. 验证

- `tools/mhxy`：**234 项 unittest 全过**（含更新后的 `test_shimen_fast.py`、`test_tuning.py` 新分支定义/顺序/心魔宝珠断言）。
- 离线真实截图 + 真实 MaaFramework（base+notch+新 override）验证：
  - 商店画面：命中「购买召唤灵」并点击 (947,635)，落在购买按钮内；
  - 选择弹窗：命中「任务召唤灵选择」并点击 (810,595)，落在上交按钮内；
  - 心魔宝珠画面：命中抄本分支并点击 (1064,583)，落在使用按钮内。
- 文档同步：`README.md`、`PROJECT_OVERVIEW.md`、SDD 台账 `.superpowers/sdd/2026-12-18-shimen-run-fixes/progress.md`。

## 5. 次日运行前检查清单

1. 手机亮屏并确认游戏在前台；当前手机结束后曾自动休眠回到桌面（`awake=false` / `com.android.systemui`），需要先唤醒并切回游戏。
2. 无线调试地址若变化：`adb mdns services` 找 `_adb-tls-connect._tcp` 再 `adb connect`（或 `phone-turbo reconnect`）。
3. 账户留足银币（购买召唤灵野猪约 6,000 银币/只）。
4. 启动控制服务：
   `cd worktree && tools/mhxy/.venv/bin/python -m tools.mhxy.runner serve --host 127.0.0.1 --port 19850`
5. 下发任务：`POST http://127.0.0.1:19850/start?task=shimen_renwu`。
6. 若再遇未覆盖界面：先 `POST /stop`（不再有 BACK 死循环），截图记录界面后补分支即可。
