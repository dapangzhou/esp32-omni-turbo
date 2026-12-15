#pragma once
/**
 * wifi_portal.h — 纯 ESP-IDF 多 Wi-Fi 记忆管理 + 自动故障切换 + SoftAP Captive Portal 网页控制台
 *
 * 控制台支持：
 * 1. 扫描附近 2.4G Wi-Fi 并配网；
 * 2. 管理最多 5 组已保存 Wi-Fi（无缝兼容原 NVS）；
 * 3. 可视化配置独立免电脑 AI 语音后端（STT / LLM / TTS URL、Key、Model、Voice、WakeNet9 开关，内置硅基流动/DeepSeek/OpenAI 模板）；
 * 4. 拖拽 .bin 双槽无线 HTTP OTA 刷机；
 * 5. Wi-Fi 省电模式、发射功率、OLED 自动休眠调优。
 */

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <algorithm>
#include <string>
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "hw_config.h"
#include "nvs_store.h"

struct SavedWifi {
  std::string ssid;
  std::string pass;
};

class WifiPortalManager {
 public:
  SavedWifi list[OMNI_MAX_WIFI];
  int count = 0;

  bool connected = false;
  bool apMode = false;
  bool sleepMode = false;
  int txPowerDbm = 20;
  std::string currentSsid;
  std::string ipStr = "0.0.0.0";

  void begin() {
    if (inited_) return;
    eg_ = xEventGroupCreate();
    esp_netif_init();
    esp_event_loop_create_default();
    staNetif_ = esp_netif_create_default_wifi_sta();
    apNetif_ = esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);
    esp_wifi_set_storage(WIFI_STORAGE_RAM);

    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &WifiPortalManager::eventHandler, this, nullptr);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &WifiPortalManager::eventHandler, this, nullptr);

    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_start();
    esp_netif_set_hostname(staNetif_, OMNI_MDNS_NAME);
    inited_ = true;
  }

  void load(NvsStore& nvs) {
    sleepMode = nvs.getBool("wifi_sleep", false);
    txPowerDbm = std::max(8, std::min(20, (int)nvs.getInt("wifi_tx", 20)));
    count = std::max(0, std::min(OMNI_MAX_WIFI, (int)nvs.getInt("wifi_n", 0)));
    for (int i = 0; i < count; i++) {
      list[i].ssid = nvs.getString(("w_s" + std::to_string(i)).c_str(), "");
      list[i].pass = nvs.getString(("w_p" + std::to_string(i)).c_str(), "");
    }
    int w = 0;
    for (int i = 0; i < count; i++) {
      if (!list[i].ssid.empty()) {
        if (w != i) list[w] = list[i];
        w++;
      }
    }
    count = w;
    if (count == 0) {
      std::string os = nvs.getString("ssid", "");
      std::string op = nvs.getString("pass", "");
      if (!os.empty()) {
        list[0] = {os, op};
        count = 1;
        save(nvs);
      }
    }
  }

  void save(NvsStore& nvs) {
    nvs.putInt("wifi_n", count);
    for (int i = 0; i < OMNI_MAX_WIFI; i++) {
      std::string ks = "w_s" + std::to_string(i);
      std::string kp = "w_p" + std::to_string(i);
      if (i < count) {
        nvs.putString(ks.c_str(), list[i].ssid);
        nvs.putString(kp.c_str(), list[i].pass);
      } else {
        nvs.remove(ks.c_str());
        nvs.remove(kp.c_str());
      }
    }
    if (count > 0) {
      nvs.putString("ssid", list[0].ssid);
      nvs.putString("pass", list[0].pass);
    }
    nvs.putBool("wifi_sleep", sleepMode);
    nvs.putInt("wifi_tx", txPowerDbm);
  }

  void addOrPromote(NvsStore& nvs, const std::string& ssid, const std::string& pass) {
    if (ssid.empty()) return;
    int existing = -1;
    for (int i = 0; i < count; i++) if (list[i].ssid == ssid) { existing = i; break; }
    if (existing >= 0) {
      for (int i = existing; i > 0; i--) list[i] = list[i - 1];
      list[0] = {ssid, pass};
    } else {
      int limit = std::min(count, OMNI_MAX_WIFI - 1);
      for (int i = limit; i > 0; i--) list[i] = list[i - 1];
      list[0] = {ssid, pass};
      if (count < OMNI_MAX_WIFI) count++;
    }
    save(nvs);
  }

  bool removeAt(NvsStore& nvs, int idx) {
    if (idx < 0 || idx >= count) return false;
    for (int i = idx; i < count - 1; i++) list[i] = list[i + 1];
    count--;
    save(nvs);
    return true;
  }

  bool setDefault(NvsStore& nvs, int idx) {
    if (idx <= 0 || idx >= count) return idx == 0 && count > 0;
    SavedWifi c = list[idx];
    for (int i = idx; i > 0; i--) list[i] = list[i - 1];
    list[0] = c;
    save(nvs);
    return true;
  }

  void applyRadioPower() {
    esp_wifi_set_ps(sleepMode ? WIFI_PS_MIN_MODEM : WIFI_PS_NONE);
    int8_t qdbm = (int8_t)std::max(32, std::min(80, txPowerDbm * 4));
    esp_wifi_set_max_tx_power(qdbm);
  }

  int getRssi() const {
    if (!connected) return -100;
    wifi_ap_record_t rec = {};
    if (esp_wifi_sta_get_ap_info(&rec) == ESP_OK) return rec.rssi;
    return -100;
  }

  bool connectOne(const std::string& ssid, const std::string& pass, uint32_t timeoutMs = 11000) {
    if (ssid.empty()) return false;
    connected = false;
    retryCount_ = 0;
    connecting_ = true;
    xEventGroupClearBits(eg_, kBitGotIp | kBitFailed);

    wifi_config_t wcfg = {};
    strncpy((char*)wcfg.sta.ssid, ssid.c_str(), sizeof(wcfg.sta.ssid) - 1);
    strncpy((char*)wcfg.sta.password, pass.c_str(), sizeof(wcfg.sta.password) - 1);
    wcfg.sta.threshold.authmode = pass.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_PSK;

    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(60));
    esp_wifi_set_config(WIFI_IF_STA, &wcfg);
    esp_wifi_connect();

    EventBits_t bits = xEventGroupWaitBits(eg_, kBitGotIp, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeoutMs));
    connecting_ = false;
    if (bits & kBitGotIp) {
      currentSsid = ssid;
      applyRadioPower();
      return true;
    }
    return false;
  }

  void startCaptiveAp() {
    apMode = true;
    wifi_config_t apCfg = {};
    strncpy((char*)apCfg.ap.ssid, OMNI_AP_SSID, sizeof(apCfg.ap.ssid) - 1);
    apCfg.ap.ssid_len = strlen(OMNI_AP_SSID);
    apCfg.ap.max_connection = 4;
    apCfg.ap.authmode = WIFI_AUTH_OPEN;
    apCfg.ap.channel = 1;
    esp_wifi_set_mode(WIFI_MODE_APSTA);
    esp_wifi_set_config(WIFI_IF_AP, &apCfg);
    if (!dnsTask_) {
      dnsStop_ = false;
      xTaskCreate(dnsServerTask, "captive_dns", 3072, this, 3, &dnsTask_);
    }
  }

  void stopCaptiveAp() {
    if (!apMode) return;
    apMode = false;
    dnsStop_ = true;
    esp_wifi_set_mode(WIFI_MODE_STA);
  }

  std::string savedListJson() const {
    std::string j = "[";
    for (int i = 0; i < count; i++) {
      if (i > 0) j += ",";
      j += "{\"idx\":" + std::to_string(i) + ",\"ssid\":\"" + escJson(list[i].ssid) + "\"}";
    }
    j += "]";
    return j;
  }

  std::string scanNearbyJson() {
    wifi_scan_config_t sc = {};
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) return "[]";
    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    if (n == 0) return "[]";
    uint16_t cap = std::min<uint16_t>(n, 24);
    wifi_ap_record_t* recs = (wifi_ap_record_t*)calloc(cap, sizeof(wifi_ap_record_t));
    if (!recs) return "[]";
    esp_wifi_scan_get_ap_records(&cap, recs);
    std::string j = "[";
    bool first = true;
    for (uint16_t i = 0; i < cap; i++) {
      std::string s((const char*)recs[i].ssid);
      if (s.empty()) continue;
      bool dup = false;
      for (uint16_t k = 0; k < i; k++) if (s == (const char*)recs[k].ssid) { dup = true; break; }
      if (dup) continue;
      if (!first) j += ",";
      first = false;
      j += "{\"ssid\":\"" + escJson(s) + "\",\"rssi\":" + std::to_string(recs[i].rssi)
         + ",\"enc\":" + std::string(recs[i].authmode != WIFI_AUTH_OPEN ? "true" : "false") + "}";
    }
    j += "]";
    free(recs);
    return j;
  }

  static std::string escJson(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
      if (c == '"') out += "\\\"";
      else if (c == '\\') out += "\\\\";
      else if (c == '\n') out += "\\n";
      else if (c == '\r') out += "\\r";
      else if ((uint8_t)c >= 32) out += c;
    }
    return out;
  }

 private:
  static constexpr EventBits_t kBitGotIp  = BIT0;
  static constexpr EventBits_t kBitFailed = BIT1;
  bool inited_ = false;
  EventGroupHandle_t eg_ = nullptr;
  esp_netif_t* staNetif_ = nullptr;
  esp_netif_t* apNetif_ = nullptr;
  TaskHandle_t dnsTask_ = nullptr;
  volatile bool dnsStop_ = false;
  volatile bool connecting_ = false;
  volatile int retryCount_ = 0;

  static void eventHandler(void* arg, esp_event_base_t base, int32_t id, void* data) {
    auto* self = static_cast<WifiPortalManager*>(arg);
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
      self->connected = false;
      self->ipStr = "0.0.0.0";
      if (self->connecting_ && self->retryCount_ < 5) {
        self->retryCount_ = self->retryCount_ + 1;
        esp_wifi_connect(); // 应对 BLE/Wi-Fi 2.4GHz 射频共存首次握手碰撞，自动秒重试
      } else if (!self->apMode && !self->currentSsid.empty()) {
        esp_wifi_connect(); // 运行期路由器重启或信号抖动自动重连
      }
      xEventGroupSetBits(self->eg_, kBitFailed);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
      auto* ev = static_cast<ip_event_got_ip_t*>(data);
      char buf[20];
      esp_ip4addr_ntoa(&ev->ip_info.ip, buf, sizeof(buf));
      self->ipStr = buf;
      self->connected = true;
      self->retryCount_ = 0;
      xEventGroupSetBits(self->eg_, kBitGotIp);
    }
  }

  // 极简 Captive Portal DNS 应答器（将所有 A 记录指向 192.168.4.1）
  static void dnsServerTask(void* arg) {
    auto* self = static_cast<WifiPortalManager*>(arg);
    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) { self->dnsTask_ = nullptr; vTaskDelete(nullptr); return; }
    struct timeval tv = {1, 0};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(53);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (bind(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
      close(sock); self->dnsTask_ = nullptr; vTaskDelete(nullptr); return;
    }
    uint8_t buf[512];
    while (!self->dnsStop_) {
      struct sockaddr_in cli = {};
      socklen_t clen = sizeof(cli);
      int n = recvfrom(sock, buf, sizeof(buf) - 16, 0, (struct sockaddr*)&cli, &clen);
      if (n < 12) continue;
      buf[2] |= 0x80; // Response
      buf[3] |= 0x80; // RA
      buf[6] = 0; buf[7] = 1; // ANCOUNT = 1
      buf[8] = 0; buf[9] = 0; buf[10] = 0; buf[11] = 0;
      uint8_t ans[16] = {0xC0, 0x0C, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00, 0x00, 0x3C, 0x00, 0x04, 192, 168, 4, 1};
      memcpy(buf + n, ans, 16);
      sendto(sock, buf, n + 16, 0, (struct sockaddr*)&cli, clen);
    }
    close(sock);
    self->dnsTask_ = nullptr;
    vTaskDelete(nullptr);
  }
};

static const char OMNI_PORTAL_HTML[] = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>小胖 ESP32-Omni-IDF 独立语音控制台</title>
<style>
:root{--bg:#0f172a;--card:#1e293b;--fg:#f1f5f9;--muted:#94a3b8;--pri:#38bdf8;--ok:#22c55e;--err:#ef4444;}
*{box-sizing:border-box}body{margin:0;padding:14px;background:var(--bg);color:var(--fg);font:14px/1.5 -apple-system,BlinkMacSystemFont,sans-serif}
.wrap{max-width:560px;margin:0 auto}h1{font-size:19px;margin:4px 0 12px;color:var(--pri)}
.card{background:var(--card);border-radius:12px;padding:14px;margin-bottom:12px;border:1px solid #334155}
h2{font-size:15px;margin:0 0 10px}label{display:block;color:var(--muted);font-size:12px;margin:8px 0 4px}
input[type=text],input[type=password],input[type=number],select{width:100%;padding:9px;border-radius:8px;border:1px solid #475569;background:#0f172a;color:#fff}
button{padding:9px 14px;border:0;border-radius:8px;background:var(--pri);color:#0f172a;font-weight:600;cursor:pointer;margin-top:8px;margin-right:6px}
button.sec{background:#334155;color:#fff}button.del{background:#7f1d1d;color:#fecaca;padding:4px 9px;font-size:12px;margin:0}
.row{display:flex;justify-content:space-between;align-items:center;padding:7px 8px;border-radius:8px;background:#0f172a;margin-top:6px;gap:8px}
.ssid{font-weight:600;word-break:break-all}.meta{font-size:12px;color:var(--muted)}.msg{margin-top:8px;font-size:13px;color:var(--ok)}
.err{color:var(--err)}.prog{height:8px;background:#0f172a;border-radius:4px;overflow:hidden;margin-top:8px}
.prog>div{height:100%;width:0;background:var(--pri);transition:width .2s}
</style>
</head>
<body>
<div class="wrap">
  <h1>小胖 · ESP32 独立语音控制台</h1>
  <div class="card" id="statBox">正在读取设备状态...</div>

  <div class="card">
    <h2>1. 独立 AI 语音配置（免电脑对话 + 小胖离线唤醒）</h2>
    <div>
      <button class="sec" onclick="preset('opencode')">OpenCode 单Key全栈（小胖默认）</button>
      <button class="sec" onclick="preset('sf_all')">全套硅基流动</button>
      <button class="sec" onclick="preset('openai')">OpenAI 标准接口</button>
    </div>
    <label>片上离线唤醒词「小胖 / 你好小胖」 (MultiNet7)</label>
    <select id="wakeEn"><option value="1">开启（喊“小胖”或“你好小胖”随时唤醒/打断）</option><option value="0">关闭（仅按键触发）</option></select>
    <label>片上独立对话模式（脱离电脑直连 OpenCode + 片上离线中文播报）</label>
    <select id="aiEn"><option value="1">开启（芯片独立完成 STT+DeepSeek+离线TTS）</option><option value="0">关闭（交由 Mac 桌面守护进程接管）</option></select>
    <label>语音识别 STT URL（默认复用 OpenCode Key）</label><input id="sttUrl" type="text">
    <label>语音识别 STT 模型</label><input id="sttModel" type="text">
    <label>STT API Key（OpenCode模式可留空自动复用 LLM Key）</label><input id="sttKey" type="password" placeholder="留空自动复用 LLM Key">
    <label>对话大模型 LLM URL</label><input id="llmUrl" type="text">
    <label>对话大模型 LLM 模型</label><input id="llmModel" type="text">
    <label>LLM API Key（留空不改）</label><input id="llmKey" type="password" placeholder="oc_sk_...">
    <label>可选云端 TTS URL（留空 Key 则自动走片上离线中文语音合成）</label><input id="ttsUrl" type="text">
    <label>可选云端 TTS 模型 / 音色</label>
    <div style="display:flex;gap:6px"><input id="ttsModel" type="text" placeholder="模型"><input id="ttsVoice" type="text" placeholder="音色"></div>
    <label>可选云端 TTS Key（无需填写，默认片上离线中文发音）</label><input id="ttsKey" type="password" placeholder="可选，留空走片上离线TTS">
    <button onclick="saveAi()">保存 AI 配置</button>
    <button class="sec" onclick="testAi()">发一句测试独立对话</button>
    <div class="msg" id="aiMsg"></div>
  </div>

  <div class="card">
    <h2>2. Wi-Fi 连接与多网络自动切换</h2>
    <button class="sec" onclick="scanWifi()">扫描附近 2.4G Wi-Fi</button>
    <div id="scanList"></div>
    <label>Wi-Fi 名称 (SSID)</label><input id="ssid" type="text">
    <label>Wi-Fi 密码</label><input id="pass" type="password">
    <button onclick="connectWifi()">保存并连接</button>
    <div class="msg" id="wifiMsg"></div>
    <div id="savedList" style="margin-top:8px">加载中...</div>
  </div>

  <div class="card">
    <h2>3. 无线 OTA 固件升级（免插线）</h2>
    <input id="otaFile" type="file" accept=".bin">
    <button onclick="uploadOta()">开始无线刷机</button>
    <div class="prog"><div id="otaBar"></div></div>
    <div class="msg" id="otaMsg"></div>
  </div>

  <div class="card">
    <h2>4. 省电与显示设置</h2>
    <label>Wi-Fi 省电模式</label><select id="sleepMode"><option value="0">关闭（低延迟优先）</option><option value="1">开启（Modem Sleep）</option></select>
    <label>Wi-Fi 最大发射功率 (8-20 dBm)</label><input id="txDbm" type="number" min="8" max="20" value="20">
    <label>OLED 自动暗屏 / 熄屏秒数 (0=关闭)</label>
    <div style="display:flex;gap:6px"><input id="dimSec" type="number" value="60"><input id="sleepSec" type="number" value="180"></div>
    <button onclick="saveAdv()">保存高级设置</button>
    <button class="sec" onclick="rebootDev()">重启设备</button>
    <div class="msg" id="advMsg"></div>
  </div>
</div>
<script>
function preset(p){
  if(p==='opencode'){
    sttUrl.value='https://opencode.ai/inference/go/openai/v1/chat/completions'; sttModel.value='mimo-v2.6-flash';
    llmUrl.value='https://opencode.ai/inference/go/openai/v1/chat/completions'; llmModel.value='deepseek-v4.1-flash';
    ttsUrl.value='https://api.siliconflow.cn/v1/audio/speech'; ttsModel.value='FunAudioLLM/CosyVoice2-0.5B'; ttsVoice.value='FunAudioLLM/CosyVoice2-0.5B:anna';
  }else if(p==='sf_all'){
    sttUrl.value='https://api.siliconflow.cn/v1/audio/transcriptions'; sttModel.value='FunAudioLLM/SenseVoiceSmall';
    llmUrl.value='https://api.siliconflow.cn/v1/chat/completions'; llmModel.value='deepseek-ai/DeepSeek-V3';
    ttsUrl.value='https://api.siliconflow.cn/v1/audio/speech'; ttsModel.value='FunAudioLLM/CosyVoice2-0.5B'; ttsVoice.value='FunAudioLLM/CosyVoice2-0.5B:anna';
  }else{
    sttUrl.value='https://api.openai.com/v1/audio/transcriptions'; sttModel.value='whisper-1';
    llmUrl.value='https://api.openai.com/v1/chat/completions'; llmModel.value='gpt-4o-mini';
    ttsUrl.value='https://api.openai.com/v1/audio/speech'; ttsModel.value='tts-1'; ttsVoice.value='alloy';
  }
}
async function refresh(){
  try{
    const s=await (await fetch('/api/status')).json();
    statBox.innerHTML=
      `<b>固件</b> ${s.version} | <b>OTA槽</b> ${s.ota_slot} | <b>时间</b> ${s.time||'未同步'}<br>`+
      `<b>唤醒词</b> ${s.ai.wakenet_ready?(s.ai.wake_enabled?'小胖 / 你好小胖 运行中':'已暂停'):'未加载'} | <b>片上离线TTS</b> ${s.ai.offline_tts_ready?'就绪':'未刷语音包'}<br>`+
      `<b>Wi-Fi</b> ${s.wifi.connected?(s.wifi.ssid+' ('+s.wifi.ip+', '+s.wifi.rssi+'dBm)'):'未连接'} | <b>PSRAM</b> ${s.psram_free_kb}/${s.psram_total_kb} KB`;
    sleepMode.value=s.wifi.sleep_mode?'1':'0'; txDbm.value=s.wifi.tx_dbm||20;
    dimSec.value=s.oled.dim_sec??60; sleepSec.value=s.oled.sleep_sec??180;
    const ai=await (await fetch('/api/ai?action=config')).json();
    wakeEn.value=ai.wake_enabled?'1':'0'; aiEn.value=ai.enabled?'1':'0';
    sttUrl.value=ai.stt_url||''; sttModel.value=ai.stt_model||'';
    llmUrl.value=ai.llm_url||''; llmModel.value=ai.llm_model||'';
    ttsUrl.value=ai.tts_url||''; ttsModel.value=ai.tts_model||''; ttsVoice.value=ai.tts_voice||'';
    aiMsg.innerText=`独立闭环=${ai.standalone_ready?'就绪(可脱机)':'未就绪'} | STT=${ai.has_stt_key?'已通(OpenCode)':'未设'} | LLM=${ai.has_llm_key?'已设':'未设'} | TTS=${ai.has_tts_key?'云端':'片上离线中文'}`;
    const w=await (await fetch('/api/wifi?action=list')).json();
    savedList.innerHTML=(w.saved||[]).map(x=>`<div class="row"><span class="ssid">${x.idx===0?'★ ':''}${x.ssid}</span><div>${x.idx>0?`<button class="sec" style="margin:0 4px 0 0;padding:4px 8px;font-size:12px" onclick="setDef(${x.idx})">首选</button>`:''}<button class="del" onclick="delWifi(${x.idx})">删除</button></div></div>`).join('')||'<div class="meta">暂无保存网络</div>';
  }catch(e){statBox.innerText='读取状态失败: '+e;}
}
async function saveAi(){
  const payload={enabled:aiEn.value==='1',wake_enabled:wakeEn.value==='1',stt_url:sttUrl.value.trim(),stt_model:sttModel.value.trim(),llm_url:llmUrl.value.trim(),llm_model:llmModel.value.trim(),tts_url:ttsUrl.value.trim(),tts_model:ttsModel.value.trim(),tts_voice:ttsVoice.value.trim()};
  if(sttKey.value.trim()) payload.stt_key=sttKey.value.trim();
  if(llmKey.value.trim()) payload.llm_key=llmKey.value.trim();
  if(ttsKey.value.trim()) payload.tts_key=ttsKey.value.trim();
  const r=await (await fetch('/api/ai?action=config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(payload)})).json();
  aiMsg.className=r.ok?'msg':'msg err'; aiMsg.innerText=r.ok?'AI 配置已保存至 NVS！':('失败: '+r.error);
  sttKey.value=''; llmKey.value=''; ttsKey.value=''; refresh();
}
async function testAi(){
  const q=prompt('输入一句测试文本（直接由芯片独立查天气或调 LLM+TTS）','乐清今天天气怎么样');
  if(!q) return;
  aiMsg.innerText='芯片正在独立处理中...';
  const r=await (await fetch('/api/ai?action=chat&text='+encodeURIComponent(q))).json();
  aiMsg.innerText=r.ok?('回复: '+r.reply):('失败: '+r.error);
}
async function scanWifi(){
  scanList.innerHTML='<div class="meta">扫描中...</div>';
  const r=await (await fetch('/api/wifi?action=scan')).json();
  scanList.innerHTML=(r.networks||[]).map(n=>`<div class="row" style="cursor:pointer" onclick="ssid.value='${n.ssid.replace(/'/g,"\\'")}';pass.focus()"><span class="ssid">${n.ssid}</span><span class="meta">${n.rssi} dBm ${n.enc?'🔒':''}</span></div>`).join('')||'<div class="meta">未扫描到信号</div>';
}
async function connectWifi(){
  if(!ssid.value.trim()) return;
  wifiMsg.innerText='正在连接...';
  const r=await (await fetch(`/api/wifi?action=connect&ssid=${encodeURIComponent(ssid.value.trim())}&pass=${encodeURIComponent(pass.value)}`)).json();
  wifiMsg.className=r.ok?'msg':'msg err'; wifiMsg.innerText=r.ok?('已连接 '+r.ip):('失败: '+r.error); setTimeout(refresh,1500);
}
async function delWifi(i){await fetch('/api/wifi?action=delete&idx='+i);refresh();}
async function setDef(i){await fetch('/api/wifi?action=default&idx='+i);refresh();}
async function saveAdv(){
  await fetch(`/api/wifi?action=power&sleep=${sleepMode.value}&tx_dbm=${txDbm.value}`);
  await fetch(`/api/oled?dim_sec=${dimSec.value}&sleep_sec=${sleepSec.value}`);
  advMsg.innerText='已保存生效'; refresh();
}
function uploadOta(){
  const f=otaFile.files[0]; if(!f) return;
  const xhr=new XMLHttpRequest(); xhr.open('POST','/api/ota',true);
  xhr.setRequestHeader('Content-Type','application/octet-stream');
  xhr.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded/e.total*100);otaBar.style.width=p+'%';otaMsg.innerText='上传刷写中 '+p+'%...';}};
  xhr.onload=()=>{try{const r=JSON.parse(xhr.responseText);otaMsg.className=r.ok?'msg':'msg err';otaMsg.innerText=r.ok?'无线升级成功，正在重启...':('失败: '+r.error);}catch(e){otaMsg.innerText=xhr.responseText;}};
  xhr.send(f);
}
async function rebootDev(){await fetch('/api/reboot');alert('正在重启');}
refresh();
</script>
</body>
</html>)HTML";
