/**
 * main.cpp — 小胖 ESP32-Omni-IDF (ESP-IDF v5.5 原生全栈独立语音助手 v2.0.0-idf)
 *
 * 全硬件 + 片上离线唤醒 + 无需电脑独立对话 + 桌面增强全兼容：
 * - ESP-SR v2 AFE (NSNet2 降噪 + VADNet1 断句) + WakeNet9（「你好小智」片上离线唤醒，喊醒即打断播报）
 * - 纯片上独立 AI 对话（OpenCode DeepSeek v4.1 Flash + 硅基流动/OpenAI STT & 流式 PCM TTS + 本地 0ms 硬件技能 + 芯片直连 Open-Meteo 天气）
 * - SSD1306 128x32 简体中文（3,811 字）+ 23 种动态像素 Emoji + 55ms 丝滑跑马灯 + 图形状态栏 + 防烧屏休眠 + NTP 精准时钟
 * - WS2812 RGB 炫彩/呼吸/彩虹/声控灯 + GPIO18 PWM 台灯 + 4 路物理按键完整快捷 + NimBLE BLE HID
 * - 多 Wi-Fi 自动切换 + SoftAP Captive Portal 网页控制台 + 双 4 MB 槽无线 HTTP OTA 升级 + 全兼容 /api REST 接口
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <algorithm>
#include <string>
#include <vector>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_coexist.h"
#include "esp_sntp.h"
#include "esp_http_server.h"
#include "nvs_flash.h"
#include "mdns.h"
#include "cJSON.h"

#include "hw_config.h"
#include "nvs_store.h"
#include "oled_ssd1306.h"
#include "rgb_led.h"
#include "buttons_gpio.h"
#include "ble_hid.h"
#include "wifi_portal.h"
#include "audio_sr_engine.h"
#include "offline_tts.h"
#include "standalone_ai.h"

static const char* TAG = "XIAOPANG";

static NvsStore gNvs;
static OledSsd1306 gOled;
static RgbLedController gRgb;
static ButtonManager gButtons;
static LampAndGpioController gGpio;
static OmniBleHid gBleHid;
static WifiPortalManager gWifi;
static AudioSrEngine gAudio;
static OfflineTtsEngine gOfflineTts;
static StandaloneAiEngine gAi;

static httpd_handle_t gHttpd = nullptr;

// 屏幕防烧屏休眠状态
static uint32_t gLastActivityMs = 0;
static uint32_t gOledDimSec = OLED_DEFAULT_DIM_SEC;
static uint32_t gOledSleepSec = OLED_DEFAULT_SLEEP_SEC;
static uint8_t gSavedContrast = 200;
static std::string gOledPowerState = "active";
static uint32_t gDashReturnAtMs = 0;
static std::string gCachedI2cJson = "[\"0x3c\"]";

// 纯蓝牙脱机自动刷抖音状态机（不点赞、不关注、随机 3~10 秒间隔）
static volatile bool gBleDouyinRunning = false;
static uint32_t gBleDouyinEndMs = 0;
static uint32_t gBleDouyinNextSwipeMs = 0;
static int gBleDouyinCount = 0;

// 异步 AI 独立对话队列（支持 WAV 语音轮次、文本/0ms离线直达指令、以及唤醒瞬间 TLS 预热）
enum AiJobType : uint8_t { AI_JOB_WAV = 0, AI_JOB_TEXT = 1, AI_JOB_PREWARM = 2 };
struct AiJob {
  AiJobType type;
  uint8_t* wavCopy;
  size_t wavLen;
  char text[256];
  bool waitSync;
};
static QueueHandle_t gAiQueue = nullptr;
static SemaphoreHandle_t gAiSyncDoneSem = nullptr;
static volatile bool gAiSyncOk = false;

// ======================== 轻量工具函数 ========================

static std::string urlDecode(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); i++) {
    if (in[i] == '%' && i + 2 < in.size()) {
      char hex[3] = {in[i + 1], in[i + 2], 0};
      out.push_back((char)strtol(hex, nullptr, 16));
      i += 2;
    } else if (in[i] == '+') {
      out.push_back(' ');
    } else {
      out.push_back(in[i]);
    }
  }
  return out;
}

static std::string getQueryParam(httpd_req_t* req, const char* key, const std::string& def = "") {
  size_t qlen = httpd_req_get_url_query_len(req);
  if (qlen == 0 || qlen > 1020) return def;
  std::string qs(qlen + 1, '\0');
  if (httpd_req_get_url_query_str(req, qs.data(), qlen + 1) != ESP_OK) return def;
  char val[384] = {0};
  if (httpd_query_key_value(qs.c_str(), key, val, sizeof(val)) == ESP_OK) {
    return urlDecode(val);
  }
  return def;
}

static bool hasQueryParam(httpd_req_t* req, const char* key) {
  size_t qlen = httpd_req_get_url_query_len(req);
  if (qlen == 0 || qlen > 1020) return false;
  std::string qs(qlen + 1, '\0');
  if (httpd_req_get_url_query_str(req, qs.data(), qlen + 1) != ESP_OK) return false;
  char val[16] = {0};
  return httpd_query_key_value(qs.c_str(), key, val, sizeof(val)) == ESP_OK;
}

static int getQueryInt(httpd_req_t* req, const char* key, int def) {
  std::string v = getQueryParam(req, key, "");
  return v.empty() ? def : atoi(v.c_str());
}

static esp_err_t sendJson(httpd_req_t* req, int code, const std::string& body) {
  char st[32];
  snprintf(st, sizeof(st), "%d %s", code, code == 200 ? "OK" : (code == 400 ? "Bad Request" : (code == 404 ? "Not Found" : "Error")));
  httpd_resp_set_status(req, st);
  httpd_resp_set_type(req, "application/json; charset=utf-8");
  httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
  return httpd_resp_send(req, body.c_str(), body.size());
}

static std::string getRunningOtaSlot() {
  const esp_partition_t* p = esp_ota_get_running_partition();
  return p ? std::string(p->label) : "unknown";
}

static std::string getLocalTimeString(bool shortHmsOnly = false) {
  time_t now = time(nullptr);
  if (now < 1700000000L) return "";
  struct tm t; localtime_r(&now, &t);
  char buf[80];
  if (shortHmsOnly) snprintf(buf, sizeof(buf), "%02d:%02d:%02d", t.tm_hour, t.tm_min, t.tm_sec);
  else snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
  return buf;
}

static void touchActivity() {
  gLastActivityMs = omni_millis();
  if (!gOled.present) return;
  if (gOledPowerState == "sleep") {
    gOled.setPower(true);
    gOled.setContrast(gSavedContrast);
    gOledPowerState = "active";
  } else if (gOledPowerState == "dim") {
    gOled.setContrast(gSavedContrast);
    gOledPowerState = "active";
  }
}

static void refreshDashboard() {
  if (!gOled.present || !gOled.dashboardMode || !gOled.powerOn) return;
  gOled.showDashboard(
    getLocalTimeString(true), gWifi.connected, gWifi.getRssi(), gWifi.apMode,
    gAudio.volume, gBleHid.connected, gRgb.mode, gGpio.lampOn, gWifi.ipStr,
    gAudio.wakenetReady && gAudio.wakeEnabled
  );
}

static std::string buildStatusJson() {
  uint32_t flashBytes = 16 * 1024 * 1024;
  esp_flash_get_size(nullptr, &flashBytes);
  size_t psramTotal = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
  size_t psramFree = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  size_t heapFree = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);

  std::string j = "{";
  j += "\"ok\":true";
  j += ",\"name\":\"小胖\"";
  j += ",\"version\":\"" OMNI_FW_VERSION "\"";
  j += ",\"ota_slot\":\"" + getRunningOtaSlot() + "\"";
  j += ",\"time\":\"" + getLocalTimeString(false) + "\"";
  j += ",\"chip\":\"ESP32-S3\",\"cpu_mhz\":240";
  j += ",\"uptime_ms\":" + std::to_string(omni_millis());
  j += ",\"flash_mb\":" + std::to_string(flashBytes / (1024 * 1024));
  j += ",\"psram_total_kb\":" + std::to_string(psramTotal / 1024);
  j += ",\"psram_free_kb\":" + std::to_string(psramFree / 1024);
  j += ",\"heap_free_kb\":" + std::to_string(heapFree / 1024);
  j += ",\"wifi\":{\"connected\":" + std::string(gWifi.connected ? "true" : "false")
     + ",\"ssid\":\"" + WifiPortalManager::escJson(gWifi.connected ? gWifi.currentSsid : (gWifi.count > 0 ? gWifi.list[0].ssid : "")) + "\""
     + ",\"ip\":\"" + gWifi.ipStr + "\""
     + ",\"rssi\":" + std::to_string(gWifi.getRssi())
     + ",\"mdns\":\"" OMNI_MDNS_NAME ".local\""
     + ",\"ap_mode\":" + std::string(gWifi.apMode ? "true" : "false")
     + ",\"ap_ssid\":\"" OMNI_AP_SSID "\""
     + ",\"saved_count\":" + std::to_string(gWifi.count)
     + ",\"sleep_mode\":" + std::string(gWifi.sleepMode ? "true" : "false")
     + ",\"tx_dbm\":" + std::to_string(gWifi.txPowerDbm) + "}";
  j += ",\"i2c_devices\":" + gCachedI2cJson;
  char addrBuf[8]; snprintf(addrBuf, sizeof(addrBuf), "0x%02x", gOled.i2cAddr);
  j += ",\"oled\":{\"present\":" + std::string(gOled.present ? "true" : "false")
     + ",\"addr\":\"" + std::string(addrBuf) + "\""
     + ",\"width\":" + std::to_string(gOled.width)
     + ",\"height\":" + std::to_string(gOled.height)
     + ",\"power\":" + std::string(gOled.powerOn ? "true" : "false")
     + ",\"state\":\"" + gOledPowerState + "\""
     + ",\"contrast\":" + std::to_string(gOled.contrast)
     + ",\"dim_sec\":" + std::to_string(gOledDimSec)
     + ",\"sleep_sec\":" + std::to_string(gOledSleepSec)
     + ",\"emotion\":\"" + gOled.currentEmotion + "\""
     + ",\"zh_chars\":" + std::to_string(ZH12_COUNT)
     + ",\"dashboard\":" + std::string(gOled.dashboardMode ? "true" : "false") + "}";
  char dbBuf[32]; snprintf(dbBuf, sizeof(dbBuf), "%.1f", (double)gAudio.lastDb);
  char rmsBuf[32]; snprintf(rmsBuf, sizeof(rmsBuf), "%.1f", (double)gAudio.lastRms);
  j += ",\"audio\":{\"spk_ready\":" + std::string(gAudio.spkReady ? "true" : "false")
     + ",\"mic_ready\":" + std::string(gAudio.micReady ? "true" : "false")
     + ",\"mode\":\"simplex\""
     + ",\"volume\":" + std::to_string(gAudio.volume)
     + ",\"playing\":" + std::string(gAudio.playing ? "true" : "false")
     + ",\"buffered_bytes\":" + std::to_string((unsigned long)gAudio.getBufferedBytes())
     + ",\"stream_gen\":" + std::to_string((unsigned long)gAudio.streamGen)
     + ",\"mic_db\":" + std::string(dbBuf)
     + ",\"mic_rms\":" + std::string(rmsBuf)
     + ",\"ptt_active\":" + std::string(gAudio.pttActive ? "true" : "false")
     + ",\"ptt_ready\":" + std::string(gAudio.pttReady ? "true" : "false") + "}";
  j += ",\"ai\":{\"enabled\":" + std::string(gAi.cfg.enabled ? "true" : "false")
     + ",\"standalone_ready\":" + std::string((gAi.cfg.enabled && gAi.hasEffectiveSttKey() && !gAi.cfg.llmKey.empty()) ? "true" : "false")
     + ",\"wakenet_ready\":" + std::string(gAudio.wakenetReady ? "true" : "false")
     + ",\"wake_enabled\":" + std::string(gAudio.wakeEnabled ? "true" : "false")
     + ",\"wake_model\":\"" + WifiPortalManager::escJson(gAudio.wakeModelName) + "\""
     + ",\"busy\":" + std::string(gAi.busy ? "true" : "false")
     + ",\"stt_model\":\"" + WifiPortalManager::escJson(gAi.cfg.sttModel) + "\""
     + ",\"llm_model\":\"" + WifiPortalManager::escJson(gAi.cfg.llmModel) + "\""
     + ",\"offline_tts_ready\":" + std::string(gOfflineTts.ready ? "true" : "false")
     + ",\"offline_tts_voice\":\"" + WifiPortalManager::escJson(gOfflineTts.voiceName) + "\""
     + ",\"has_stt_key\":" + std::string(gAi.hasEffectiveSttKey() ? "true" : "false")
     + ",\"has_llm_key\":" + std::string(!gAi.cfg.llmKey.empty() ? "true" : "false")
     + ",\"has_tts_key\":" + std::string(!gAi.cfg.ttsKey.empty() ? "true" : "false") + "}";
  j += ",\"led\":{\"mode\":\"" + gRgb.mode + "\",\"r\":" + std::to_string(gRgb.r)
     + ",\"g\":" + std::to_string(gRgb.g) + ",\"b\":" + std::to_string(gRgb.b)
     + ",\"brightness\":" + std::to_string(gRgb.brightness) + "}";
  j += ",\"lamp\":{\"on\":" + std::string(gGpio.lampOn ? "true" : "false")
     + ",\"duty\":" + std::to_string(gGpio.lampDuty) + ",\"gpio\":" + std::to_string(PIN_LAMP_GPIO) + "}";
  j += ",\"ble_hid\":{\"enabled\":" + std::string(gBleHid.enabled ? "true" : "false")
     + ",\"connected\":" + std::string(gBleHid.connected ? "true" : "false")
     + ",\"name\":\"" OMNI_BLE_NAME "\"}";
  j += ",\"events\":" + gButtons.eventsJson(false);
  j += "}";
  return j;
}

static bool mhxyHttpGet(const std::string& path, std::string& out) {
  if (!gWifi.connected) return false;
  std::string base = gNvs.getString("mhxy_base", "");
  if (base.empty()) return false;
  while (!base.empty() && base.back() == '/') base.pop_back();
  std::string url = base + path;
  esp_http_client_config_t cfg = {};
  cfg.url = url.c_str();
  cfg.timeout_ms = 4000;
  cfg.method = HTTP_METHOD_GET;
  esp_http_client_handle_t cli = esp_http_client_init(&cfg);
  if (!cli) return false;
  bool ok = false;
  if (esp_http_client_open(cli, 0) == ESP_OK) {
    esp_http_client_fetch_headers(cli);
    int status = esp_http_client_get_status_code(cli);
    char buf[768];
    int total = 0;
    while (total < (int)sizeof(buf) - 1) {
      int r = esp_http_client_read(cli, buf + total, (int)sizeof(buf) - 1 - total);
      if (r <= 0) break;
      total += r;
    }
    buf[total] = 0;
    out.assign(buf, total);
    ok = (status >= 200 && status < 300);
  }
  esp_http_client_close(cli);
  esp_http_client_cleanup(cli);
  return ok;
}

static LocalSkillCallbacks makeSkillCallbacks() {
  LocalSkillCallbacks cb;
  cb.showOled = [](const std::string& emo, const std::string& title, const std::string& body) {
    touchActivity();
    gOled.showEmotionMessage(emo, title, body);
  };
  cb.setLed = [](const std::string& m, int r, int g, int b, int bri) {
    gRgb.set(m, r, g, b, bri);
  };
  cb.setLamp = [](bool on, int duty) { gGpio.setLamp(on, duty); };
  cb.setVolume = [](int vol) {
    gAudio.setVolume(vol);
  };
  cb.runSelfTest = []() {
    gRgb.flashTest();
    gAudio.playPreset("boot");
  };
  cb.setSrPaused = [](bool paused) { gAudio.srPaused = paused; };
  cb.beginAudioStream = []() -> uint32_t { return gAudio.beginStream(true); };
  cb.pushAudioStream = [](const uint8_t* data, size_t len, uint32_t gen) -> size_t {
    return gAudio.pushStreamPcm(data, len, gen);
  };
  cb.isStreamAlive = [](uint32_t gen) -> bool { return gen == gAudio.streamGen; };
  cb.speakOffline = [](const std::string& text) -> bool {
    if (!gOfflineTts.ready) return false;
    return gOfflineTts.speak(
      text,
      []() -> uint32_t { return gAudio.beginStream(true); },
      [](const uint8_t* d, size_t n, uint32_t g) -> size_t { return gAudio.pushStreamPcm(d, n, g); },
      [](uint32_t g) -> bool { return g == gAudio.streamGen; },
      3
    );
  };
  cb.speakOfflineAppend = [](const std::string& text, uint32_t gen) -> bool {
    if (!gOfflineTts.ready) return false;
    return gOfflineTts.speakAppend(
      text,
      gen,
      [](const uint8_t* d, size_t n, uint32_t g) -> size_t { return gAudio.pushStreamPcm(d, n, g); },
      [](uint32_t g) -> bool { return g == gAudio.streamGen; },
      3
    );
  };
  cb.isBleConnected = []() -> bool { return gBleHid.connected; };
  cb.hidAction = [](const std::string& act) -> bool {
    if (!gBleHid.connected) return false;
    if (act == "home") return gBleHid.sendHome();
    if (act == "back") return gBleHid.sendBack();
    if (act == "recent") return gBleHid.sendRecent();
    if (act == "play") return gBleHid.sendConsumer(0x00CD);
    if (act == "next") return gBleHid.sendConsumer(0x00B5);
    if (act == "prev") return gBleHid.sendConsumer(0x00B6);
    if (act == "vol_up") return gBleHid.sendConsumer(0x00E9);
    if (act == "vol_down") return gBleHid.sendConsumer(0x00EA);
    if (act == "mute") return gBleHid.sendConsumer(0x00E2);
    if (act == "swipe_up") return gBleHid.swipeNormalized(0.52f, 0.78f, 0.48f, 0.22f, 220);
    if (act == "swipe_down") return gBleHid.swipeNormalized(0.50f, 0.25f, 0.50f, 0.78f, 220);
    if (act == "swipe_left") return gBleHid.swipeNormalized(0.80f, 0.50f, 0.20f, 0.50f, 200);
    if (act == "swipe_right") return gBleHid.swipeNormalized(0.20f, 0.50f, 0.80f, 0.50f, 200);
    if (act == "tap_center") return gBleHid.tapNormalized(0.50f, 0.50f, 40);
    if (act == "double_tap") return gBleHid.doubleTapNormalized(0.50f, 0.50f, 35);
    if (act == "long_press_center") return gBleHid.longPressNormalized(0.50f, 0.50f, 700);
    if (act == "enter") return gBleHid.sendKey(0x28);
    return false;
  };
  cb.toggleAutoDouyin = [](bool start, int minutes) -> int {
    if (start) {
      gBleDouyinCount = 0;
      gBleDouyinRunning = true;
      uint32_t now = omni_millis();
      gBleDouyinEndMs = now + (uint32_t)std::max(1, std::min(60, minutes)) * 60000UL;
      gBleDouyinNextSwipeMs = now + 2000;
      return 0;
    }
    int c = gBleDouyinCount;
    gBleDouyinRunning = false;
    return c;
  };
  cb.mhxyRequest = [](const std::string& path, std::string& response) -> bool {
    return mhxyHttpGet(path, response);
  };
  return cb;
}

// 独立 AI 对话后台任务（高优先级 5 + 16 KB PSRAM 栈，彻底免被后台 SR 任务抢占饿死）
static void standaloneAiTask(void* arg) {
  (void)arg;
  LocalSkillCallbacks cb = makeSkillCallbacks();
  AiJob job = {};
  while (true) {
    if (xQueueReceive(gAiQueue, &job, portMAX_DELAY) == pdTRUE) {
      if (job.type == AI_JOB_PREWARM) {
        gAi.prewarmConnection(cb);
        continue;
      }
      gRgb.set("solid", 255, 180, 0, 42);
      bool ok = false;
      if (job.type == AI_JOB_TEXT) {
        ok = gAi.handleTextTurn(job.text, cb);
      } else if (job.wavCopy && job.wavLen > 44) {
        ok = gAi.handleWavTurn(job.wavCopy, job.wavLen, cb);
        free(job.wavCopy);
      }
      gRgb.set("breathe", 0, 180, 255, 36, 2000);
      gDashReturnAtMs = omni_millis() + 4500;
      if (job.waitSync && gAiSyncDoneSem) {
        gAiSyncOk = ok;
        xSemaphoreGive(gAiSyncDoneSem);
      }
    }
  }
}

static void onWifiOnline() {
  esp_coex_preference_set(ESP_COEX_PREFER_BALANCE);
  if (gWifi.apMode) gWifi.stopCaptiveAp();
  mdns_free();
  if (mdns_init() == ESP_OK) {
    mdns_hostname_set(OMNI_MDNS_NAME);
    mdns_instance_name_set("Xiaopang ESP32-Omni-IDF");
    mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
  }
  setenv("TZ", "CST-8", 1);
  tzset();
  if (!esp_sntp_enabled()) {
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_setservername(1, "pool.ntp.org");
    esp_sntp_init();
  }
  gRgb.set("breathe", 0, 180, 255, 36, 2000);
  gOled.dashboardMode = true;
  touchActivity();
  refreshDashboard();
  ESP_LOGI(TAG, "WiFi Connected! SSID=%s IP=%s", gWifi.currentSsid.c_str(), gWifi.ipStr.c_str());
}

static void enterApConfigMode() {
  touchActivity();
  gAudio.abortPlayback();
  gWifi.startCaptiveAp();
  gRgb.set("blink", 180, 50, 255, 42, 600);
  gAudio.playPreset("notify");
  gOled.showEmotionMessage("cool", "网页配网", std::string(OMNI_AP_SSID) + " 192.168.4.1");
}

static void connectBestSavedWifi() {
  if (gWifi.count == 0) { enterApConfigMode(); return; }
  for (int i = 0; i < gWifi.count; i++) {
    gOled.showEmotionMessage("thinking", "正在连网", gWifi.list[i].ssid);
    if (gWifi.connectOne(gWifi.list[i].ssid, gWifi.list[i].pass, 11000)) {
      onWifiOnline();
      return;
    }
  }
  enterApConfigMode();
}

// ======================== HTTP Server 全部路由 ========================

static esp_err_t hPortal(httpd_req_t* req) {
  touchActivity();
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  return httpd_resp_send(req, OMNI_PORTAL_HTML, strlen(OMNI_PORTAL_HTML));
}

static esp_err_t hCaptive(httpd_req_t* req) {
  if (gWifi.apMode) {
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://192.168.4.1/");
    return httpd_resp_send(req, "", 0);
  }
  return hPortal(req);
}

static esp_err_t hStatus(httpd_req_t* req) { return sendJson(req, 200, buildStatusJson()); }

static esp_err_t hTime(httpd_req_t* req) {
  std::string t = getLocalTimeString(false);
  return sendJson(req, 200, "{\"ok\":true,\"synced\":" + std::string(!t.empty() ? "true" : "false") + ",\"time\":\"" + t + "\"}");
}

static esp_err_t hReboot(httpd_req_t* req) {
  sendJson(req, 200, "{\"ok\":true,\"rebooting\":true}");
  vTaskDelay(pdMS_TO_TICKS(350));
  esp_restart();
  return ESP_OK;
}

static esp_err_t hEmotions(httpd_req_t* req) {
  return sendJson(req, 200, "{\"ok\":true,\"count\":23,\"emotions\":[\"neutral\",\"happy\",\"laughing\",\"funny\",\"sad\",\"angry\",\"crying\",\"loving\",\"embarrassed\",\"surprised\",\"shocked\",\"thinking\",\"winking\",\"cool\",\"relaxed\",\"delicious\",\"kissy\",\"confident\",\"sleepy\",\"silly\",\"confused\",\"listening\",\"speaking\"]}");
}

static esp_err_t hOled(httpd_req_t* req) {
  touchActivity();
  if (hasQueryParam(req, "height")) { int h = getQueryInt(req, "height", 32); gNvs.putInt("oled_h", h); gOled.setHeight(h); }
  if (hasQueryParam(req, "dim_sec")) { gOledDimSec = std::max(0, std::min(3600, getQueryInt(req, "dim_sec", 60))); gNvs.putInt("oled_dim", gOledDimSec); }
  if (hasQueryParam(req, "sleep_sec")) { gOledSleepSec = std::max(0, std::min(7200, getQueryInt(req, "sleep_sec", 180))); gNvs.putInt("oled_slp", gOledSleepSec); }
  if (hasQueryParam(req, "power")) { bool p = getQueryInt(req, "power", 1) != 0; gOled.setPower(p); gOledPowerState = p ? "active" : "sleep"; }
  if (hasQueryParam(req, "contrast")) { gSavedContrast = (uint8_t)std::max(0, std::min(255, getQueryInt(req, "contrast", 200))); gOled.setContrast(gSavedContrast); }
  if (hasQueryParam(req, "invert")) gOled.setInvert(getQueryInt(req, "invert", 0) != 0);
  if (hasQueryParam(req, "dashboard")) { gOled.dashboardMode = getQueryInt(req, "dashboard", 1) != 0; if (gOled.dashboardMode) refreshDashboard(); }
  if (getQueryInt(req, "clear", 0) != 0) gOled.clearAndFlush();

  if (hasQueryParam(req, "emotion")) {
    std::string emo = getQueryParam(req, "emotion", "neutral");
    std::string title = getQueryParam(req, "title", "");
    std::string body = getQueryParam(req, "l1", getQueryParam(req, "text", ""));
    std::string l2 = getQueryParam(req, "l2", "");
    if (!l2.empty()) body = body.empty() ? l2 : (body + " " + l2);
    gOled.showEmotionMessage(emo, title, body, getQueryInt(req, "progress", -1));
  } else if (hasQueryParam(req, "title") || hasQueryParam(req, "l1") || hasQueryParam(req, "text")) {
    gOled.showMessage(getQueryParam(req, "title", "小胖"),
                      getQueryParam(req, "l1", getQueryParam(req, "text", "")),
                      getQueryParam(req, "l2", ""),
                      getQueryInt(req, "progress", -1));
  }
  return sendJson(req, 200, "{\"ok\":true,\"present\":" + std::string(gOled.present ? "true" : "false")
                  + ",\"dashboard\":" + std::string(gOled.dashboardMode ? "true" : "false")
                  + ",\"emotion\":\"" + gOled.currentEmotion + "\",\"zh_chars\":" + std::to_string(ZH12_COUNT) + "}");
}

static esp_err_t hLed(httpd_req_t* req) {
  touchActivity();
  gRgb.set(getQueryParam(req, "mode", ""),
           hasQueryParam(req, "r") ? getQueryInt(req, "r", -1) : -1,
           hasQueryParam(req, "g") ? getQueryInt(req, "g", -1) : -1,
           hasQueryParam(req, "b") ? getQueryInt(req, "b", -1) : -1,
           hasQueryParam(req, "brightness") ? getQueryInt(req, "brightness", -1) : -1,
           hasQueryParam(req, "speed_ms") ? getQueryInt(req, "speed_ms", -1) : -1);
  return sendJson(req, 200, "{\"ok\":true,\"mode\":\"" + gRgb.mode + "\",\"r\":" + std::to_string(gRgb.r)
                  + ",\"g\":" + std::to_string(gRgb.g) + ",\"b\":" + std::to_string(gRgb.b)
                  + ",\"brightness\":" + std::to_string(gRgb.brightness) + "}");
}

static esp_err_t hLamp(httpd_req_t* req) {
  touchActivity();
  bool on = getQueryInt(req, "on", 1) != 0;
  int duty = hasQueryParam(req, "duty") ? getQueryInt(req, "duty", 255) : -1;
  gGpio.setLamp(on, duty);
  return sendJson(req, 200, "{\"ok\":true,\"on\":" + std::string(gGpio.lampOn ? "true" : "false")
                  + ",\"duty\":" + std::to_string(gGpio.lampDuty) + "}");
}

static esp_err_t hGpio(httpd_req_t* req) {
  touchActivity();
  int pin = getQueryInt(req, "pin", -1);
  std::string act = getQueryParam(req, "action", "read");
  if (!isSafeUserGPIO(pin)) return sendJson(req, 400, "{\"ok\":false,\"error\":\"pin out of safe whitelist\"}");
  if (act == "write") {
    int val = getQueryInt(req, "value", 0) ? 1 : 0;
    gpio_set_direction((gpio_num_t)pin, GPIO_MODE_OUTPUT);
    gpio_set_level((gpio_num_t)pin, val);
    return sendJson(req, 200, "{\"ok\":true,\"pin\":" + std::to_string(pin) + ",\"value\":" + std::to_string(val) + "}");
  } else if (act == "adc") {
    return sendJson(req, 200, "{\"ok\":true,\"pin\":" + std::to_string(pin) + ",\"mv\":" + std::to_string(gGpio.readAdcMv(pin)) + "}");
  }
  gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT);
  return sendJson(req, 200, "{\"ok\":true,\"pin\":" + std::to_string(pin) + ",\"value\":" + std::to_string(gpio_get_level((gpio_num_t)pin)) + "}");
}

static esp_err_t hTone(httpd_req_t* req) {
  touchActivity();
  if (hasQueryParam(req, "preset")) gAudio.playPreset(getQueryParam(req, "preset", "notify"));
  else gAudio.playTone(getQueryInt(req, "freq", 880), std::max(10, std::min(3000, getQueryInt(req, "ms", 150))));
  return sendJson(req, 200, "{\"ok\":true,\"spk_ready\":" + std::string(gAudio.spkReady ? "true" : "false") + "}");
}

static esp_err_t hVolume(httpd_req_t* req) {
  touchActivity();
  if (hasQueryParam(req, "value")) { gAudio.setVolume(getQueryInt(req, "value", 75)); gNvs.putInt("vol", gAudio.volume); }
  if (hasQueryParam(req, "mute")) { bool m = gAudio.toggleMute(); gNvs.putInt("vol", gAudio.volume); return sendJson(req, 200, "{\"ok\":true,\"muted\":" + std::string(m ? "true" : "false") + ",\"volume\":" + std::to_string(gAudio.volume) + "}"); }
  return sendJson(req, 200, "{\"ok\":true,\"volume\":" + std::to_string(gAudio.volume) + ",\"mode\":\"simplex\"}");
}

static esp_err_t hAudioStop(httpd_req_t* req) {
  touchActivity();
  bool was = gAudio.abortPlayback();
  if (was && gOled.present) gOled.showEmotionMessage("neutral", "已打断", "等待下一句");
  return sendJson(req, 200, "{\"ok\":true,\"aborted\":true,\"was_playing\":" + std::string(was ? "true" : "false")
                  + ",\"stream_gen\":" + std::to_string((unsigned long)gAudio.streamGen) + "}");
}

// 兼容 multipart/form-data 与原始流式 POST /api/audio/play_pcm（含 ?append=1&gen=N 代号锁！）
static esp_err_t hPlayPcm(httpd_req_t* req) {
  touchActivity();
  bool append = getQueryInt(req, "append", 0) != 0;
  uint32_t reqGen = (uint32_t)getQueryInt(req, "gen", 0);
  if (append && reqGen > 0 && reqGen != gAudio.streamGen) {
    // 丢弃过期分片 body 避免断连
    char sink[512]; int rem = req->content_len;
    while (rem > 0) { int r = httpd_req_recv(req, sink, std::min<int>(sizeof(sink), rem)); if (r <= 0) break; rem -= r; }
    return sendJson(req, 200, "{\"ok\":true,\"bytes_played\":0,\"aborted\":true,\"stream_gen\":" + std::to_string((unsigned long)gAudio.streamGen) + "}");
  }

  uint32_t gen = gAudio.beginStream(!append);
  char ct[128] = {0};
  httpd_req_get_hdr_value_str(req, "Content-Type", ct, sizeof(ct));
  bool isMultipart = (strstr(ct, "multipart/") != nullptr);

  uint8_t* buf = (uint8_t*)heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) return sendJson(req, 500, "{\"ok\":false,\"error\":\"oom\"}");
  size_t pushed = 0;
  bool aborted = false;
  bool headerStripped = !isMultipart;
  std::string hdrAccum;

  int remaining = req->content_len;
  while (remaining > 0) {
    int r = httpd_req_recv(req, (char*)buf, std::min<int>(8192, remaining));
    if (r <= 0) { if (r == HTTPD_SOCK_ERR_TIMEOUT) continue; break; }
    remaining -= r;
    const uint8_t* ptr = buf;
    size_t len = (size_t)r;

    if (!headerStripped) {
      hdrAccum.append((const char*)buf, len);
      size_t pos = hdrAccum.find("\r\n\r\n");
      if (pos == std::string::npos) continue;
      headerStripped = true;
      size_t start = pos + 4;
      ptr = (const uint8_t*)hdrAccum.data() + start;
      len = hdrAccum.size() - start;
    }

    // 末尾 multipart boundary 约 50~70 字节，在最后一块简单截掉 "\r\n--"
    if (isMultipart && remaining == 0 && len > 8) {
      for (size_t k = len - 4; k > 0 && k + 80 >= len; k--) {
        if (ptr[k] == '\r' && ptr[k + 1] == '\n' && ptr[k + 2] == '-' && ptr[k + 3] == '-') {
          len = k;
          break;
        }
      }
    }
    len &= ~size_t(1);
    if (!aborted && len > 0) {
      size_t n = gAudio.pushStreamPcm(ptr, len, gen);
      pushed += n;
      if (n < len) aborted = true;
    }
    if (!hdrAccum.empty()) hdrAccum.clear();
  }
  free(buf);

  return sendJson(req, 200, "{\"ok\":true,\"bytes_played\":" + std::to_string((unsigned long)pushed)
                  + ",\"aborted\":" + std::string(aborted ? "true" : "false")
                  + ",\"playing\":" + std::string(gAudio.playing ? "true" : "false")
                  + ",\"buffered_bytes\":" + std::to_string((unsigned long)gAudio.getBufferedBytes())
                  + ",\"stream_gen\":" + std::to_string((unsigned long)gen) + "}");
}

static esp_err_t hMic(httpd_req_t* req) {
  char buf[160];
  snprintf(buf, sizeof(buf), "{\"ok\":%s,\"rms\":%.1f,\"db\":%.1f,\"level\":%.3f}",
           gAudio.micReady ? "true" : "false", (double)gAudio.lastRms, (double)gAudio.lastDb, (double)gAudio.micLevel);
  return sendJson(req, 200, buf);
}

static esp_err_t hRecord(httpd_req_t* req) {
  touchActivity();
  gAudio.abortPlayback();
  std::string secS = getQueryParam(req, "sec", "4.0");
  float sec = strtof(secS.c_str(), nullptr); if (sec <= 0.2f) sec = 4.0f;
  bool autoStop = getQueryInt(req, "auto_stop", 0) != 0;
  int silenceMs = getQueryInt(req, "silence_ms", 900);
  size_t wavLen = 0;
  uint8_t* wav = gAudio.recordWavPsram(sec, wavLen, autoStop, silenceMs);
  if (!wav || wavLen <= 44) { if (wav) free(wav); return sendJson(req, 500, "{\"ok\":false,\"error\":\"record failed\"}"); }
  httpd_resp_set_type(req, "audio/wav");
  httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=esp32_rec.wav");
  esp_err_t err = httpd_resp_send(req, (const char*)wav, wavLen);
  free(wav);
  return err;
}

static esp_err_t hPttWav(httpd_req_t* req) {
  touchActivity();
  size_t wavLen = 0;
  const uint8_t* wav = gAudio.getPttWav(wavLen);
  if (!wav || wavLen <= 44) return sendJson(req, 404, "{\"ok\":false,\"error\":\"no ptt recording ready\"}");
  httpd_resp_set_type(req, "audio/wav");
  esp_err_t err = httpd_resp_send(req, (const char*)wav, wavLen);
  gAudio.clearPttReady();
  return err;
}

static esp_err_t hLoopback(httpd_req_t* req) {
  touchActivity();
  float sec = strtof(getQueryParam(req, "sec", "3.0").c_str(), nullptr); if (sec <= 0.2f) sec = 3.0f;
  gOled.showEmotionMessage("listening", "音频环回", "请说话测试");
  gAudio.playPreset("ptt_start");
  float rms = 0, dur = 0; int peak = 0;
  bool ok = gAudio.runLoopback(sec, rms, peak, dur);
  gOled.dashboardMode = true; refreshDashboard();
  if (!ok) return sendJson(req, 500, "{\"ok\":false,\"error\":\"loopback failed\"}");
  char buf[128]; snprintf(buf, sizeof(buf), "{\"ok\":true,\"duration_s\":%.2f,\"rms\":%.1f,\"peak\":%d}", dur, rms, peak);
  return sendJson(req, 200, buf);
}

static esp_err_t hEvents(httpd_req_t* req) {
  bool clr = getQueryInt(req, "clear", 0) != 0;
  return sendJson(req, 200, "{\"ok\":true,\"playing\":" + std::string(gAudio.playing ? "true" : "false")
                  + ",\"events\":" + gButtons.eventsJson(clr) + "}");
}

static esp_err_t hHid(httpd_req_t* req) {
  touchActivity();
  std::string act = getQueryParam(req, "action", "status");
  if (act == "status") return sendJson(req, 200, gBleHid.debugJson());
  if (act == "enable") { gBleHid.begin(); return sendJson(req, 200, "{\"ok\":true,\"enabled\":true}"); }
  if (!gBleHid.connected) return sendJson(req, 400, "{\"ok\":false,\"error\":\"BLE HID not connected\"}");
  bool ok = false;
  if (act == "tap") {
    ok = gBleHid.tapNormalized(strtof(getQueryParam(req, "nx", "0.5").c_str(), nullptr),
                               strtof(getQueryParam(req, "ny", "0.5").c_str(), nullptr),
                               getQueryInt(req, "hold_ms", 40));
  } else if (act == "swipe") {
    ok = gBleHid.swipeNormalized(strtof(getQueryParam(req, "nx1", "0.5").c_str(), nullptr),
                                 strtof(getQueryParam(req, "ny1", "0.78").c_str(), nullptr),
                                 strtof(getQueryParam(req, "nx2", "0.5").c_str(), nullptr),
                                 strtof(getQueryParam(req, "ny2", "0.22").c_str(), nullptr),
                                 getQueryInt(req, "dur_ms", 220));
  } else if (act == "scroll") {
    ok = gBleHid.scrollWheel(getQueryInt(req, "delta", -3));
  } else if (act == "text") ok = gBleHid.typeAscii(getQueryParam(req, "text", ""));
  else if (act == "home") ok = gBleHid.sendHome();
  else if (act == "back") ok = gBleHid.sendBack();
  else if (act == "recent") ok = gBleHid.sendRecent();
  else if (act == "enter") ok = gBleHid.sendKey(0x28);
  else if (act == "vol_up") ok = gBleHid.sendConsumer(0x00E9);
  else if (act == "vol_down") ok = gBleHid.sendConsumer(0x00EA);
  else if (act == "mute") ok = gBleHid.sendConsumer(0x00E2);
  else if (act == "play") ok = gBleHid.sendConsumer(0x00CD);
  else if (act == "next") ok = gBleHid.sendConsumer(0x00B5);
  else if (act == "prev") ok = gBleHid.sendConsumer(0x00B6);
  return sendJson(req, 200, "{\"ok\":" + std::string(ok ? "true" : "false")
                  + ",\"action\":\"" + act + "\",\"last_rc\":" + std::to_string(gBleHid.lastNotifyRc) + "}");
}

static esp_err_t hMhxy(httpd_req_t* req) {
  touchActivity();
  std::string base = getQueryParam(req, "base", "");
  if (!base.empty()) {
    while (!base.empty() && base.back() == '/') base.pop_back();
    gNvs.putString("mhxy_base", base);
  }
  std::string cur = gNvs.getString("mhxy_base", "");
  return sendJson(req, 200, "{\"ok\":true,\"base\":\"" + WifiPortalManager::escJson(cur) + "\"}");
}

static esp_err_t hWifi(httpd_req_t* req) {
  touchActivity();
  std::string act = getQueryParam(req, "action", "list");
  if (act == "list") {
    return sendJson(req, 200, "{\"ok\":true,\"ap_mode\":" + std::string(gWifi.apMode ? "true" : "false")
                    + ",\"sleep_mode\":" + std::string(gWifi.sleepMode ? "true" : "false")
                    + ",\"tx_dbm\":" + std::to_string(gWifi.txPowerDbm)
                    + ",\"saved\":" + gWifi.savedListJson() + "}");
  } else if (act == "scan") {
    return sendJson(req, 200, "{\"ok\":true,\"networks\":" + gWifi.scanNearbyJson() + "}");
  } else if (act == "connect" || act == "add") {
    std::string s = getQueryParam(req, "ssid", "");
    std::string p = getQueryParam(req, "pass", "");
    if (s.empty()) return sendJson(req, 400, "{\"ok\":false,\"error\":\"missing ssid\"}");
    gWifi.addOrPromote(gNvs, s, p);
    if (act == "add") return sendJson(req, 200, "{\"ok\":true,\"saved\":" + gWifi.savedListJson() + "}");
    if (gWifi.connectOne(s, p, 12000)) {
      onWifiOnline();
      return sendJson(req, 200, "{\"ok\":true,\"ip\":\"" + gWifi.ipStr + "\",\"ssid\":\"" + WifiPortalManager::escJson(s) + "\"}");
    }
    return sendJson(req, 500, "{\"ok\":false,\"error\":\"connect timeout\"}");
  } else if (act == "delete") {
    bool ok = gWifi.removeAt(gNvs, getQueryInt(req, "idx", -1));
    return sendJson(req, ok ? 200 : 400, "{\"ok\":" + std::string(ok ? "true" : "false") + ",\"saved\":" + gWifi.savedListJson() + "}");
  } else if (act == "default") {
    bool ok = gWifi.setDefault(gNvs, getQueryInt(req, "idx", 0));
    return sendJson(req, ok ? 200 : 400, "{\"ok\":" + std::string(ok ? "true" : "false") + ",\"saved\":" + gWifi.savedListJson() + "}");
  } else if (act == "power") {
    if (hasQueryParam(req, "sleep")) gWifi.sleepMode = getQueryInt(req, "sleep", 0) != 0;
    if (hasQueryParam(req, "tx_dbm")) gWifi.txPowerDbm = std::max(8, std::min(20, getQueryInt(req, "tx_dbm", 20)));
    gWifi.save(gNvs); gWifi.applyRadioPower();
    return sendJson(req, 200, "{\"ok\":true,\"sleep_mode\":" + std::string(gWifi.sleepMode ? "true" : "false") + ",\"tx_dbm\":" + std::to_string(gWifi.txPowerDbm) + "}");
  } else if (act == "ap") {
    if (getQueryInt(req, "on", 1) != 0) enterApConfigMode();
    else { gWifi.stopCaptiveAp(); gOled.dashboardMode = true; refreshDashboard(); }
    return sendJson(req, 200, "{\"ok\":true,\"ap_mode\":" + std::string(gWifi.apMode ? "true" : "false") + "}");
  }
  return sendJson(req, 400, "{\"ok\":false,\"error\":\"unknown action\"}");
}

// 独立 AI 配置与单轮文本直测路由（/api/ai?action=config|chat|clear|wake）
static esp_err_t hAi(httpd_req_t* req) {
  touchActivity();
  std::string act = getQueryParam(req, "action", "config");
  if (act == "config") {
    if (req->method == HTTP_POST && req->content_len > 0 && req->content_len < 4096) {
      std::string body(req->content_len, '\0');
      int got = 0;
      while (got < req->content_len) {
        int r = httpd_req_recv(req, body.data() + got, req->content_len - got);
        if (r <= 0) break;
        got += r;
      }
      body.resize(got);
      if (!gAi.updateFromJson(gNvs, body)) return sendJson(req, 400, "{\"ok\":false,\"error\":\"invalid json\"}");
      gAudio.wakeEnabled = gAi.cfg.wakeEnabled;
    }
    return sendJson(req, 200, gAi.configJson());
  } else if (act == "clear") {
    gAi.clearHistory();
    return sendJson(req, 200, "{\"ok\":true,\"cleared\":true}");
  } else if (act == "chat") {
    std::string text = getQueryParam(req, "text", "");
    if (text.empty()) return sendJson(req, 400, "{\"ok\":false,\"error\":\"missing text\"}");
    if (!gAiQueue || !gAiSyncDoneSem) return sendJson(req, 500, "{\"ok\":false,\"error\":\"ai worker not ready\"}");
    if (gAi.busy) return sendJson(req, 409, "{\"ok\":false,\"error\":\"ai busy\"}");
    xSemaphoreTake(gAiSyncDoneSem, 0); // 清空残留信号
    AiJob job = {};
    job.type = AI_JOB_TEXT;
    job.waitSync = true;
    snprintf(job.text, sizeof(job.text), "%s", text.c_str());
    if (xQueueSend(gAiQueue, &job, pdMS_TO_TICKS(500)) != pdTRUE) {
      return sendJson(req, 503, "{\"ok\":false,\"error\":\"ai queue full\"}");
    }
    if (xSemaphoreTake(gAiSyncDoneSem, pdMS_TO_TICKS(28000)) != pdTRUE) {
      return sendJson(req, 504, "{\"ok\":false,\"error\":\"ai timeout\"}");
    }
    bool ok = gAiSyncOk;
    gDashReturnAtMs = omni_millis() + 5000;
    return sendJson(req, ok ? 200 : 500, "{\"ok\":" + std::string(ok ? "true" : "false")
                    + ",\"heard\":\"" + WifiPortalManager::escJson(text)
                    + "\",\"reply\":\"" + WifiPortalManager::escJson(gAi.lastReply)
                    + "\",\"llm_ms\":" + std::to_string((unsigned)gAi.lastLlmMs)
                    + ",\"tts_ms\":" + std::to_string((unsigned)gAi.lastTtsMs)
                    + ",\"total_ms\":" + std::to_string((unsigned)gAi.lastTotalMs)
                    + ",\"error\":\"" + WifiPortalManager::escJson(gAi.lastError) + "\"}");
  } else if (act == "wav_test" && req->method == HTTP_POST) {
    if (req->content_len <= 44 || req->content_len > 384 * 1024) {
      return sendJson(req, 400, "{\"ok\":false,\"error\":\"invalid wav size\"}");
    }
    if (!gAiQueue || !gAiSyncDoneSem) return sendJson(req, 500, "{\"ok\":false,\"error\":\"ai worker not ready\"}");
    if (gAi.busy) return sendJson(req, 409, "{\"ok\":false,\"error\":\"ai busy\"}");
    uint8_t* wav = (uint8_t*)heap_caps_malloc(req->content_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wav) return sendJson(req, 500, "{\"ok\":false,\"error\":\"oom\"}");
    int got = 0;
    while (got < req->content_len) {
      int r = httpd_req_recv(req, (char*)wav + got, req->content_len - got);
      if (r <= 0) { if (r == HTTPD_SOCK_ERR_TIMEOUT) continue; break; }
      got += r;
    }
    if (got <= 44 || memcmp(wav, "RIFF", 4) != 0) {
      free(wav);
      return sendJson(req, 400, "{\"ok\":false,\"error\":\"not valid RIFF WAV\"}");
    }
    xSemaphoreTake(gAiSyncDoneSem, 0);
    AiJob job = {};
    job.type = AI_JOB_WAV;
    job.wavCopy = wav;
    job.wavLen = (size_t)got;
    job.waitSync = true;
    if (xQueueSend(gAiQueue, &job, pdMS_TO_TICKS(500)) != pdTRUE) {
      free(wav);
      return sendJson(req, 503, "{\"ok\":false,\"error\":\"ai queue full\"}");
    }
    if (xSemaphoreTake(gAiSyncDoneSem, pdMS_TO_TICKS(38000)) != pdTRUE) {
      return sendJson(req, 504, "{\"ok\":false,\"error\":\"ai timeout\"}");
    }
    bool ok = gAiSyncOk;
    gDashReturnAtMs = omni_millis() + 5000;
    return sendJson(req, ok ? 200 : 500, "{\"ok\":" + std::string(ok ? "true" : "false")
                    + ",\"heard\":\"" + WifiPortalManager::escJson(gAi.lastHeard)
                    + "\",\"reply\":\"" + WifiPortalManager::escJson(gAi.lastReply)
                    + "\",\"tts_mode\":\"" + std::string(!gAi.cfg.ttsKey.empty() ? "cloud_tts" : (gOfflineTts.ready ? "offline_esp_tts" : "none"))
                    + "\",\"stt_ms\":" + std::to_string((unsigned)gAi.lastSttMs)
                    + ",\"llm_ms\":" + std::to_string((unsigned)gAi.lastLlmMs)
                    + ",\"tts_ms\":" + std::to_string((unsigned)gAi.lastTtsMs)
                    + ",\"total_ms\":" + std::to_string((unsigned)gAi.lastTotalMs)
                    + ",\"wav_in_b\":" + std::to_string((unsigned long)gAi.lastWavInBytes)
                    + ",\"wav_sent_b\":" + std::to_string((unsigned long)gAi.lastWavSentBytes)
                    + ",\"error\":\"" + WifiPortalManager::escJson(gAi.lastError) + "\"}");
  }
  return sendJson(req, 400, "{\"ok\":false,\"error\":\"unknown ai action\"}");
}

// F14: 双 4 MB 槽无线 HTTP OTA 升级（同时兼容原始二进制直传与 multipart 上传！）
static esp_err_t hOta(httpd_req_t* req) {
  touchActivity();
  gAudio.abortPlayback();
  gAudio.srPaused = true; // OTA 擦写 SPI Flash 期间暂停 MultiNet7，避免 Flash Cache 竞争导致升级变慢
  const esp_partition_t* updatePart = esp_ota_get_next_update_partition(nullptr);
  if (!updatePart) { gAudio.srPaused = false; return sendJson(req, 500, "{\"ok\":false,\"error\":\"no ota partition\"}"); }

  esp_ota_handle_t otaHandle = 0;
  if (esp_ota_begin(updatePart, OTA_WITH_SEQUENTIAL_WRITES, &otaHandle) != ESP_OK) {
    gAudio.srPaused = false;
    return sendJson(req, 500, "{\"ok\":false,\"error\":\"esp_ota_begin failed\"}");
  }

  gRgb.set("blink", 255, 140, 0, 48, 250);
  gOled.showEmotionMessage("thinking", "小胖无线升级", "0 KB", 5);

  char ct[128] = {0};
  httpd_req_get_hdr_value_str(req, "Content-Type", ct, sizeof(ct));
  bool isMultipart = (strstr(ct, "multipart/") != nullptr);
  bool headerStripped = !isMultipart;
  std::string hdrAccum;

  // 接收缓冲可放 PSRAM；但 esp_ota_write 写 Flash 时缓存挂起无法读取外部 PSRAM，
  // 必须经内部 RAM 弹跳缓冲分块拷贝后再写入（否则整包写完才会在 esp_ota_end 校验失败）。
  uint8_t* buf = (uint8_t*)heap_caps_malloc(16384, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) { esp_ota_abort(otaHandle); return sendJson(req, 500, "{\"ok\":false,\"error\":\"oom\"}"); }
  const size_t bounceSize = 2048;
  uint8_t* bounce = (uint8_t*)heap_caps_malloc(bounceSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!bounce) {
    free(buf);
    esp_ota_abort(otaHandle);
    gAudio.srPaused = false;
    return sendJson(req, 500, "{\"ok\":false,\"error\":\"ota internal bounce oom\"}");
  }
  size_t written = 0, lastUi = 0;
  int remaining = req->content_len;
  esp_err_t writeErr = ESP_OK;

  while (remaining > 0) {
    int r = httpd_req_recv(req, (char*)buf, std::min<int>(16384, remaining));
    if (r <= 0) { if (r == HTTPD_SOCK_ERR_TIMEOUT) continue; writeErr = ESP_FAIL; break; }
    remaining -= r;
    const uint8_t* ptr = buf;
    size_t len = (size_t)r;

    if (!headerStripped) {
      hdrAccum.append((const char*)buf, len);
      size_t pos = hdrAccum.find("\r\n\r\n");
      if (pos == std::string::npos) continue;
      headerStripped = true;
      ptr = (const uint8_t*)hdrAccum.data() + pos + 4;
      len = hdrAccum.size() - (pos + 4);
    }
    if (isMultipart && remaining == 0 && len > 8) {
      for (size_t k = len - 4; k > 0 && k + 80 >= len; k--) {
        if (ptr[k] == '\r' && ptr[k + 1] == '\n' && ptr[k + 2] == '-' && ptr[k + 3] == '-') { len = k; break; }
      }
    }
    if (len > 0 && writeErr == ESP_OK) {
      size_t off = 0;
      while (off < len) {
        size_t n = std::min(bounceSize, len - off);
        memcpy(bounce, ptr + off, n);
        writeErr = esp_ota_write(otaHandle, bounce, n);
        if (writeErr != ESP_OK) break;
        off += n;
      }
      written += len;
      if (written - lastUi >= 65536) {
        lastUi = written;
        gOled.showEmotionMessage("thinking", "小胖无线升级", std::to_string(written / 1024) + " KB", std::min(95, (int)(written / 18000)));
      }
    }
    if (!hdrAccum.empty()) hdrAccum.clear();
  }
  free(buf);
  free(bounce);

  if (writeErr != ESP_OK || esp_ota_end(otaHandle) != ESP_OK || esp_ota_set_boot_partition(updatePart) != ESP_OK) {
    ESP_LOGE(TAG, "OTA failed: writeErr=%s", esp_err_to_name(writeErr));
    esp_ota_abort(otaHandle);
    gAudio.srPaused = false;
    gOled.showEmotionMessage("sad", "升级失败", "镜像校验失败");
    gAudio.playPreset("error");
    return sendJson(req, 500, "{\"ok\":false,\"error\":\"ota write or verify failed\"}");
  }

  gOled.showEmotionMessage("happy", "升级成功", "正在重启...", 100);
  gAudio.playPreset("success");
  sendJson(req, 200, "{\"ok\":true,\"bytes\":" + std::to_string((unsigned long)written)
           + ",\"prev_slot\":\"" + getRunningOtaSlot() + "\",\"next_slot\":\"" + std::string(updatePart->label) + "\",\"rebooting\":true}");
  vTaskDelay(pdMS_TO_TICKS(500));
  esp_restart();
  return ESP_OK;
}

static esp_err_t hSelfTest(httpd_req_t* req) {
  touchActivity();
  gAudio.abortPlayback();
  gOled.showEmotionMessage("cool", "小胖硬件自检", "屏幕/灯/音频", 60);
  gRgb.flashTest();
  gAudio.playPreset("boot");
  gGpio.setLamp(true, 180); vTaskDelay(pdMS_TO_TICKS(150)); gGpio.setLamp(false, 0);
  gOled.showEmotionMessage("happy", "自检全部正常", "麦" + std::to_string((int)gAudio.lastDb) + "dB", 100);
  vTaskDelay(pdMS_TO_TICKS(450));
  gOled.dashboardMode = true; refreshDashboard();
  return sendJson(req, 200, buildStatusJson());
}

static void startHttpServer() {
  httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
  cfg.max_uri_handlers = 32;
  cfg.stack_size = 8192;
  cfg.task_priority = 8;
  cfg.lru_purge_enable = true;
  cfg.uri_match_fn = httpd_uri_match_wildcard;
  esp_err_t err = httpd_start(&gHttpd, &cfg);
  ESP_LOGI(TAG, "httpd_start -> %s (heap_int=%u KB, psram=%u KB)",
           esp_err_to_name(err),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
           (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
  if (err != ESP_OK) return;

  auto reg = [](const char* uri, httpd_method_t m, esp_err_t (*fn)(httpd_req_t*)) {
    httpd_uri_t u = { .uri = uri, .method = m, .handler = fn, .user_ctx = nullptr };
    httpd_register_uri_handler(gHttpd, &u);
  };
  reg("/", HTTP_GET, hPortal);
  reg("/generate_204", HTTP_GET, hCaptive);
  reg("/hotspot-detect.html", HTTP_GET, hCaptive);
  reg("/library/test/success.html", HTTP_GET, hCaptive);
  reg("/api/status", HTTP_GET, hStatus);
  reg("/api/time", HTTP_GET, hTime);
  reg("/api/reboot", HTTP_GET, hReboot);
  reg("/api/oled/emotions", HTTP_GET, hEmotions);
  reg("/api/oled", HTTP_GET, hOled);
  reg("/api/led", HTTP_GET, hLed);
  reg("/api/lamp", HTTP_GET, hLamp);
  reg("/api/gpio", HTTP_GET, hGpio);
  reg("/api/audio/tone", HTTP_GET, hTone);
  reg("/api/audio/volume", HTTP_GET, hVolume);
  reg("/api/audio/stop", HTTP_GET, hAudioStop);
  reg("/api/audio/stop", HTTP_POST, hAudioStop);
  reg("/api/audio/play_pcm", HTTP_POST, hPlayPcm);
  reg("/api/audio/raw_pcm", HTTP_POST, hPlayPcm);
  reg("/api/audio/mic", HTTP_GET, hMic);
  reg("/api/audio/record", HTTP_GET, hRecord);
  reg("/api/audio/ptt_wav", HTTP_GET, hPttWav);
  reg("/api/audio/loopback", HTTP_GET, hLoopback);
  reg("/api/events", HTTP_GET, hEvents);
  reg("/api/hid", HTTP_GET, hHid);
  reg("/api/mhxy", HTTP_GET, hMhxy);
  reg("/api/wifi", HTTP_GET, hWifi);
  reg("/api/ai", HTTP_GET, hAi);
  reg("/api/ai", HTTP_POST, hAi);
  reg("/api/ota", HTTP_POST, hOta);
  reg("/api/selftest", HTTP_GET, hSelfTest);
}

// ======================== 主入口 app_main ========================

extern "C" void app_main(void) {
  ESP_LOGI(TAG, "=== 小胖 ESP32-Omni-IDF %s (slot=%s) ===", OMNI_FW_VERSION, getRunningOtaSlot().c_str());

  esp_err_t nvsErr = nvs_flash_init();
  if (nvsErr == ESP_ERR_NVS_NO_FREE_PAGES || nvsErr == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();
    nvs_flash_init();
  }
  gNvs.begin("omni");

  int savedOledH = gNvs.getInt("oled_h", OLED_DEFAULT_H);
  int savedVol = gNvs.getInt("vol", 75);
  gOledDimSec = (uint32_t)gNvs.getInt("oled_dim", OLED_DEFAULT_DIM_SEC);
  gOledSleepSec = (uint32_t)gNvs.getInt("oled_slp", OLED_DEFAULT_SLEEP_SEC);

  gWifi.load(gNvs);
  gAi.load(gNvs);

  gRgb.begin(PIN_RGB_LED);
  gRgb.set("breathe", 0, 140, 255, 36, 1500);
  gGpio.begin();
  gButtons.begin();

  gOled.begin(PIN_OLED_SDA, PIN_OLED_SCL, savedOledH);
  gCachedI2cJson = gOled.present ? (std::string("[\"0x") + (gOled.i2cAddr == 0x3D ? "3d" : "3c") + "\"]") : "[]";
  gSavedContrast = gOled.contrast;
  gLastActivityMs = omni_millis();
  if (gOled.present) {
    gOled.showEmotionMessage("happy", "小胖启动中", "极速加载引擎", 35);
  }

  gAiQueue = xQueueCreate(6, sizeof(AiJob));
  gAiSyncDoneSem = xSemaphoreCreateBinary();
  // 优先级 5（高于 omni_afe_fetch 的 4），彻底杜绝 AI 联网/离线 TTS 被后台任务饿死
  xTaskCreatePinnedToCoreWithCaps(standaloneAiTask, "xiaopang_ai", 16384, nullptr, 5, nullptr, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

  // 提前初始化 NimBLE BLE HID（避免被后续 AFE/Wi-Fi 碎片化连续内部 DMA SRAM）
  gBleHid.begin(OMNI_BLE_NAME);

  // 启动片上离线中文语音合成（voice_data 分区只读 mmap，零内部 SRAM 占用）
  gOfflineTts.begin();

  // 配置音频引擎与片上 MultiNet7「小胖」离线唤醒 + 13 条 0ms 离线直达命令回调
  gAudio.setVolume(savedVol);
  gAudio.wakeEnabled = gAi.cfg.wakeEnabled;
  gAudio.onWakeWordDetected = []() {
    touchActivity();
    bool standalone = (gAi.cfg.enabled && gAi.hasEffectiveSttKey());
    gButtons.enqueueCustom("wakenet", standalone ? "standalone_wake" : "wake_word_detected", 0);
    gRgb.set("breathe", 0, 255, 80, 52, 600);
    gOled.showEmotionMessage("listening", "小胖在听", "请说出你的问题");
    gAudio.playPreset("wake");
    if (standalone) {
      gAudio.startWakeUtteranceCapture();
      // 用户开口说话的 2 秒窗口内，后台提前预热 OpenCode Keep-Alive TLS 连接
      if (gAiQueue && !gAi.busy) {
        AiJob warm = {};
        warm.type = AI_JOB_PREWARM;
        xQueueSend(gAiQueue, &warm, 0);
      }
    }
  };
  gAudio.onOfflineCommand = [](int cmdId, const std::string& /*phrase*/) {
    touchActivity();
    const char* mapped = nullptr;
    switch (cmdId) {
      case 10: mapped = "开灯"; break;
      case 11: mapped = "关灯"; break;
      case 12:
      case 13: mapped = "现在几点了"; break;
      case 14: mapped = "乐清今天天气"; break;
      case 15: mapped = "彩虹灯"; break;
      case 16: mapped = "声控灯"; break;
      case 17: mapped = "呼吸灯"; break;
      case 18: mapped = "关彩灯"; break;
      case 19: mapped = "大声点"; break;
      case 20: mapped = "小声点"; break;
      case 21: mapped = "静音"; break;
      case 22: mapped = "自检"; break;
      default: break;
    }
    if (!mapped || !gAiQueue) return;
    gButtons.enqueueCustom("wakenet", "offline_cmd", cmdId);
    gAudio.playPreset("click");
    AiJob job = {};
    job.type = AI_JOB_TEXT;
    snprintf(job.text, sizeof(job.text), "%s", mapped);
    xQueueSend(gAiQueue, &job, 0);
  };
  gAudio.onWakeUtteranceReady = [](const uint8_t* wav, size_t wavLen) {
    if (!gAi.cfg.enabled || !gAiQueue || wavLen <= 44) return;
    uint8_t* copy = (uint8_t*)heap_caps_malloc(wavLen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return;
    memcpy(copy, wav, wavLen);
    AiJob job = {};
    job.type = AI_JOB_WAV;
    job.wavCopy = copy;
    job.wavLen = wavLen;
    if (xQueueSend(gAiQueue, &job, 0) != pdTRUE) free(copy);
  };
  gAudio.begin();

  // 启动 Wi-Fi + 多网自动切换 + HTTP Server（先联网再响开机音，缩短上线耗时）
  gWifi.begin();
  connectBestSavedWifi();
  startHttpServer();
  gAudio.playPreset("boot");

  ESP_LOGI(TAG, "[READY] 小胖已上线! IP=%s WakeNet9=%s",
           gWifi.ipStr.c_str(), gAudio.wakenetReady ? gAudio.wakeModelName.c_str() : "OFF");

  uint32_t lastDashMs = 0;
  uint32_t lastPttUiMs = 0;

  while (true) {
    // 1. TOUCH 按住说话（>=380ms 启动 PTT 录音；松手后独立 AI 开启则芯片自处理，否则推 ptt_ready 给 Mac！）
    uint32_t touchHoldMs = 0;
    bool touchDown = gButtons.isPressed("touch", &touchHoldMs);
    if (!gAudio.pttActive && touchDown && touchHoldMs >= 380) {
      gButtons.suppressCurrentPress("touch");
      touchActivity();
      gAudio.abortPlayback();
      gRgb.set("breathe", 0, 255, 80, 50, 600);
      gOled.showEmotionMessage("listening", "小胖在听", "松开即可发送");
      gAudio.playPreset("ptt_start");
      gAudio.startPttRecord();
      lastPttUiMs = omni_millis();
    } else if (gAudio.pttActive) {
      if (touchDown) {
        if (omni_millis() - lastPttUiMs >= 260) {
          lastPttUiMs = omni_millis();
          char tbuf[40]; snprintf(tbuf, sizeof(tbuf), "已录 %.1f秒 松开发送", (omni_millis() - gAudio.pttStartMs) / 1000.0f);
          gOled.updateBodyText(tbuf);
        }
      } else {
        uint32_t dur = gAudio.stopPttRecord();
        gAudio.playPreset("ptt_stop");
        if (dur >= 300) {
          gOled.showEmotionMessage("thinking", "小胖思考中", "正在识别语音...");
          gRgb.set("solid", 255, 180, 0, 42);
          bool standalone = (gAi.cfg.enabled && gAi.hasEffectiveSttKey());
          gButtons.enqueueCustom("touch", standalone ? "standalone_ptt" : "ptt_ready", (int)dur);
          // 芯片已配置 OpenCode / 独立 STT Key 且开启独立模式时，芯片脱离电脑直接本地全链路处理！
          if (standalone) {
            size_t wlen = 0;
            const uint8_t* wptr = gAudio.getPttWav(wlen);
            if (wptr && wlen > 44) {
              uint8_t* copy = (uint8_t*)heap_caps_malloc(wlen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
              if (copy) {
                memcpy(copy, wptr, wlen);
                AiJob job = {}; job.type = AI_JOB_WAV; job.wavCopy = copy; job.wavLen = wlen;
                if (xQueueSend(gAiQueue, &job, 0) != pdTRUE) free(copy);
              }
            }
          }
        } else {
          gOled.dashboardMode = true; refreshDashboard();
          gRgb.set("breathe", 0, 180, 255, 36, 2000);
        }
      }
    }

    // 2. 4 路物理按键响应（播报中单击 BOOT 优先硬打断！）
    ButtonEvent ev;
    if (gButtons.poll(ev)) {
      touchActivity();
      if (strcmp(ev.name, "boot") == 0 && strcmp(ev.action, "click") == 0) {
        if (gAudio.playing) {
          gAudio.abortPlayback();
          gAudio.playPreset("abort");
          gOled.showEmotionMessage("neutral", "已打断", "等待下一句");
          gButtons.enqueueCustom("boot", "abort_speaking", 0);
          gDashReturnAtMs = omni_millis() + 1800;
        } else {
          gGpio.setLamp(!gGpio.lampOn);
          gOled.dashboardMode = true;
          gAudio.playPreset("click");
          refreshDashboard();
        }
      } else if (strcmp(ev.name, "boot") == 0 && strcmp(ev.action, "double_click") == 0) {
        // 双击 BOOT：芯片独立模式已就绪时直接本地 VAD 录句对话！
        if (gAi.cfg.enabled && gAi.hasEffectiveSttKey()) {
          gAudio.abortPlayback();
          gRgb.set("breathe", 0, 255, 80, 50, 600);
          gOled.showEmotionMessage("listening", "小胖在听", "说完自动停止");
          gAudio.playPreset("wake");
          gAudio.startWakeUtteranceCapture();
        }
      } else if (strcmp(ev.name, "boot") == 0 && strcmp(ev.action, "very_long_press") == 0) {
        if (!gWifi.apMode) enterApConfigMode();
        else { gWifi.stopCaptiveAp(); gOled.dashboardMode = true; refreshDashboard(); }
      } else if (strcmp(ev.name, "vol_up") == 0 && strcmp(ev.action, "click") == 0) {
        gAudio.setVolume(gAudio.volume + 10); gNvs.putInt("vol", gAudio.volume);
        if (!gAudio.playing) gAudio.playPreset("click");
        gOled.showEmotionMessage("happy", "音量 " + std::to_string(gAudio.volume) + "%", "", gAudio.volume);
        gDashReturnAtMs = omni_millis() + 2200;
      } else if (strcmp(ev.name, "vol_up") == 0 && strcmp(ev.action, "long_press") == 0) {
        gAudio.setVolume(100); gNvs.putInt("vol", 100);
        if (!gAudio.playing) gAudio.playPreset("success");
        gOled.showEmotionMessage("confident", "最大音量", "", 100);
        gDashReturnAtMs = omni_millis() + 2200;
      } else if (strcmp(ev.name, "vol_down") == 0 && strcmp(ev.action, "click") == 0) {
        gAudio.setVolume(gAudio.volume - 10); gNvs.putInt("vol", gAudio.volume);
        if (!gAudio.playing) gAudio.playPreset("click");
        gOled.showEmotionMessage("relaxed", "音量 " + std::to_string(gAudio.volume) + "%", "", gAudio.volume);
        gDashReturnAtMs = omni_millis() + 2200;
      } else if (strcmp(ev.name, "vol_down") == 0 && strcmp(ev.action, "long_press") == 0) {
        bool muted = gAudio.toggleMute(); gNvs.putInt("vol", gAudio.volume);
        if (!muted && !gAudio.playing) gAudio.playPreset("click");
        gOled.showEmotionMessage(muted ? "sleepy" : "happy", muted ? "已静音" : ("音量 " + std::to_string(gAudio.volume) + "%"), "", gAudio.volume);
        gDashReturnAtMs = omni_millis() + 2200;
      } else if (strcmp(ev.name, "touch") == 0 && strcmp(ev.action, "click") == 0) {
        if (gRgb.mode == "breathe") gRgb.set("rainbow");
        else if (gRgb.mode == "rainbow") gRgb.set("vu");
        else if (gRgb.mode == "vu") gRgb.set("off");
        else gRgb.set("breathe", 0, 180, 255);
        if (!gAudio.playing) gAudio.playPreset("click");
        gOled.dashboardMode = true; refreshDashboard();
      }
    }

    uint32_t now = omni_millis();
    if (gAudio.playing || gAi.busy || gAudio.isWakeCapturing()) gLastActivityMs = now;

    // 2.5 纯蓝牙脱机自动刷抖音调度（随机 3~10 秒间隔，纯浏览绝不点赞关注）
    if (gBleDouyinRunning) {
      if (!gBleHid.connected || now >= gBleDouyinEndMs) {
        gBleDouyinRunning = false;
        gOled.showEmotionMessage("happy", "刷抖音完成", "共滑 " + std::to_string(gBleDouyinCount) + " 条视频");
        gDashReturnAtMs = now + 4000;
      } else if (now >= gBleDouyinNextSwipeMs && !gAi.busy) {
        float x1 = 0.46f + (float)(esp_random() % 10) * 0.01f;
        float x2 = 0.46f + (float)(esp_random() % 10) * 0.01f;
        if (gBleHid.swipeNormalized(x1, 0.78f, x2, 0.22f, 200 + (int)(esp_random() % 80))) {
          gBleDouyinCount++;
        }
        uint32_t stayMs = 3000 + (esp_random() % 7001); // 3~10 秒随机停留
        gBleDouyinNextSwipeMs = now + stayMs;
        gOled.showEmotionMessage("laughing", "蓝牙刷抖音", "已刷 " + std::to_string(gBleDouyinCount) + " 条");
      }
    }

    // 3. 播报与对话结束后自动优雅回归中文图形仪表盘
    if (gDashReturnAtMs > 0) {
      if (gAudio.playing || gAi.busy || gAudio.isWakeCapturing()) {
        gDashReturnAtMs = now + 2500;
      } else if (now >= gDashReturnAtMs) {
        gDashReturnAtMs = 0;
        gOled.dashboardMode = true;
        refreshDashboard();
      }
    }

    gRgb.tick(gAudio.micLevel);
    gOled.tick(gAudio.micLevel);

    // 4. 防烧屏自动暗屏/熄屏
    if (gOled.present && !gAudio.pttActive && !gAudio.playing && !gAi.busy && !gWifi.apMode) {
      uint32_t idleSec = (now - gLastActivityMs) / 1000UL;
      if (gOledSleepSec > 0 && idleSec >= gOledSleepSec) {
        if (gOledPowerState != "sleep") { gOled.setPower(false); gOledPowerState = "sleep"; }
      } else if (gOledDimSec > 0 && idleSec >= gOledDimSec) {
        if (gOledPowerState == "active") { gOled.setContrast(15); gOledPowerState = "dim"; }
      }
    }

    if (gOled.present && gOled.dashboardMode && gOled.powerOn && !gAudio.pttActive && (now - lastDashMs >= 1000)) {
      lastDashMs = now;
      refreshDashboard();
    }

    vTaskDelay(pdMS_TO_TICKS(15));
  }
}
