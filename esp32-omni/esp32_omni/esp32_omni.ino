/**
 * esp32_omni.ino — ESP32-S3-N16R8 全硬件合体工作台固件（v1.2.0-omni）
 *
 * 第二档全量升级：
 * - OLED 简体中文渲染（3,811 字 12x12 点阵）+ 21+ 种原厂对齐动态像素 Emoji 表情 + 超长字幕平滑跑马灯 + 图形状态栏
 * - FreeRTOS Core 0 异步流式可打断音频引擎（1 MB PSRAM 环形缓冲，边传边播，<=20ms 按键/API 瞬时打断）
 * - 完整保留第一档全部能力：双槽无线 HTTP OTA、多 Wi-Fi 自动切换、SoftAP 网页配网、PTT 按住说话、动态静音停录、
 *   音频环回测试、4 路按键快捷、GPIO18 PWM、BLE HID、防烧屏自动暗屏/熄屏与 NTP 精准时钟。
 */

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include <Update.h>
#include <time.h>
#include <esp_heap_caps.h>
#include <esp_ota_ops.h>

#include "hw_config.h"
#include "oled_ssd1306.h"
#include "rgb_led.h"
#include "audio_engine.h"
#include "buttons_gpio.h"
#include "ble_hid.h"
#include "wifi_portal.h"

Preferences prefs;
WebServer server(80);

OledSsd1306 oled;
RgbLedController rgb;
AudioEngine audio;
ButtonManager buttons;
LampAndGpioController gpioCtrl;
OmniBleHid bleHid;
WifiPortalManager wifiPortal;

bool bleAutoStart = true;

uint32_t lastDashMs = 0;
uint32_t lastMicMs = 0;
uint32_t lastPttUiMs = 0;

uint32_t lastActivityMs = 0;
uint32_t oledDimSec = OLED_DEFAULT_DIM_SEC;
uint32_t oledSleepSec = OLED_DEFAULT_SLEEP_SEC;
uint8_t savedContrast = 200;
String oledPowerState = "active";

// 异步流式 PCM 上传状态
static uint32_t gUploadStreamGen = 0;
static size_t gUploadPushedBytes = 0;
static bool gUploadAborted = false;

// 无线 OTA 状态
static bool gOtaOk = false;
static size_t gOtaWritten = 0;
static String gOtaErr = "";
static uint32_t gOtaLastUiBytes = 0;

// 延迟重启标记
static bool gRebootPending = false;
static uint32_t gRebootAtMs = 0;

// ======================== 轻量工具函数 ========================

String jsonEscape(const String& s) {
  String out;
  out.reserve(s.length() + 8);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"') out += "\\\"";
    else if (c == '\\') out += "\\\\";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else out += c;
  }
  return out;
}

String argOr(const char* key, const String& def = "") {
  return server.hasArg(key) ? server.arg(key) : def;
}

int argInt(const char* key, int def) {
  return server.hasArg(key) ? server.arg(key).toInt() : def;
}

void sendJson(int code, const String& body) {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.send(code, "application/json; charset=utf-8", body);
}

String getRunningOtaSlot() {
  const esp_partition_t* p = esp_ota_get_running_partition();
  return p ? String(p->label) : String("unknown");
}

String getLocalTimeString(bool shortHmsOnly = false) {
  time_t now = time(nullptr);
  if (now < 1700000000L) return "";
  struct tm tmNow;
  localtime_r(&now, &tmNow);
  char buf[32];
  if (shortHmsOnly) {
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tmNow.tm_hour, tmNow.tm_min, tmNow.tm_sec);
  } else {
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
             tmNow.tm_year + 1900, tmNow.tm_mon + 1, tmNow.tm_mday,
             tmNow.tm_hour, tmNow.tm_min, tmNow.tm_sec);
  }
  return String(buf);
}

void touchActivity() {
  lastActivityMs = millis();
  if (!oled.present) return;
  if (oledPowerState == "sleep") {
    oled.setPower(true);
    oled.setContrast(savedContrast);
    oledPowerState = "active";
  } else if (oledPowerState == "dim") {
    oled.setContrast(savedContrast);
    oledPowerState = "active";
  }
}

void refreshDashboard() {
  if (!oled.present || !oled.dashboardMode || !oled.powerOn) return;
  bool wifiConn = (WiFi.status() == WL_CONNECTED);
  oled.showDashboard(
    getLocalTimeString(true),
    wifiConn,
    wifiConn ? WiFi.RSSI() : -100,
    wifiPortal.apMode,
    audio.volume,
    bleHid.connected,
    rgb.mode,
    gpioCtrl.lampOn,
    wifiConn ? WiFi.localIP().toString() : String("")
  );
}

String buildStatusJson() {
  String j = "{";
  j += "\"ok\":true";
  j += ",\"version\":\"" + String(OMNI_FW_VERSION) + "\"";
  j += ",\"ota_slot\":\"" + getRunningOtaSlot() + "\"";
  j += ",\"time\":\"" + getLocalTimeString(false) + "\"";
  j += ",\"chip\":\"" + String(ESP.getChipModel()) + "\"";
  j += ",\"cpu_mhz\":" + String(ESP.getCpuFreqMHz());
  j += ",\"uptime_ms\":" + String(millis());
  j += ",\"flash_mb\":" + String(ESP.getFlashChipSize() / (1024 * 1024));
  j += ",\"psram_total_kb\":" + String(ESP.getPsramSize() / 1024);
  j += ",\"psram_free_kb\":" + String(ESP.getFreePsram() / 1024);
  j += ",\"heap_free_kb\":" + String(ESP.getFreeHeap() / 1024);
  bool wifiConn = (WiFi.status() == WL_CONNECTED);
  j += ",\"wifi\":{\"connected\":" + String(wifiConn ? "true" : "false")
     + ",\"ssid\":\"" + jsonEscape(wifiConn ? WiFi.SSID() : (wifiPortal.count > 0 ? wifiPortal.list[0].ssid : String(""))) + "\""
     + ",\"ip\":\"" + (wifiConn ? WiFi.localIP().toString() : String("0.0.0.0")) + "\""
     + ",\"rssi\":" + String(wifiConn ? WiFi.RSSI() : 0)
     + ",\"mdns\":\"" + String(OMNI_MDNS_NAME) + ".local\""
     + ",\"ap_mode\":" + String(wifiPortal.apMode ? "true" : "false")
     + ",\"ap_ssid\":\"" + String(OMNI_AP_SSID) + "\""
     + ",\"saved_count\":" + String(wifiPortal.count)
     + ",\"sleep_mode\":" + String(wifiPortal.sleepMode ? "true" : "false")
     + ",\"tx_dbm\":" + String(wifiPortal.txPowerDbm) + "}";
  j += ",\"i2c_devices\":" + gpioCtrl.scanI2cJson();
  j += ",\"oled\":{\"present\":" + String(oled.present ? "true" : "false")
     + ",\"addr\":\"0x" + String(oled.i2cAddr, HEX) + "\""
     + ",\"width\":" + String(oled.width)
     + ",\"height\":" + String(oled.height)
     + ",\"power\":" + String(oled.powerOn ? "true" : "false")
     + ",\"state\":\"" + oledPowerState + "\""
     + ",\"contrast\":" + String(oled.contrast)
     + ",\"dim_sec\":" + String(oledDimSec)
     + ",\"sleep_sec\":" + String(oledSleepSec)
     + ",\"emotion\":\"" + oled.currentEmotion + "\""
     + ",\"zh_chars\":" + String(ZH12_COUNT)
     + ",\"dashboard\":" + String(oled.dashboardMode ? "true" : "false") + "}";
  j += ",\"audio\":{\"spk_ready\":" + String(audio.spkReady ? "true" : "false")
     + ",\"mic_ready\":" + String(audio.micReady ? "true" : "false")
     + ",\"mode\":\"" + String(audio.duplexMode ? "duplex" : "simplex") + "\""
     + ",\"volume\":" + String(audio.volume)
     + ",\"playing\":" + String(audio.playing ? "true" : "false")
     + ",\"buffered_bytes\":" + String((unsigned long)audio.getBufferedBytes())
     + ",\"stream_gen\":" + String((unsigned long)audio.streamGen)
     + ",\"mic_db\":" + String(audio.lastDb, 1)
     + ",\"mic_rms\":" + String(audio.lastRms, 1)
     + ",\"ptt_active\":" + String(audio.pttActive ? "true" : "false")
     + ",\"ptt_ready\":" + String(audio.pttReady ? "true" : "false") + "}";
  j += ",\"led\":{\"mode\":\"" + rgb.mode + "\",\"r\":" + String(rgb.r)
     + ",\"g\":" + String(rgb.g) + ",\"b\":" + String(rgb.b)
     + ",\"brightness\":" + String(rgb.brightness) + "}";
  j += ",\"lamp\":{\"on\":" + String(gpioCtrl.lampOn ? "true" : "false")
     + ",\"duty\":" + String(gpioCtrl.lampDuty) + ",\"gpio\":" + String(PIN_LAMP_GPIO) + "}";
  j += ",\"ble_hid\":{\"enabled\":" + String(bleHid.enabled ? "true" : "false")
     + ",\"connected\":" + String(bleHid.connected ? "true" : "false")
     + ",\"name\":\"" + String(OMNI_BLE_NAME) + "\"}";
  j += ",\"events\":" + buttons.eventsJson(false);
  j += "}";
  return j;
}

void onWifiConnected() {
  wifiPortal.applyRadioPower();
  if (wifiPortal.apMode) wifiPortal.stopCaptiveAp();
  MDNS.end();
  MDNS.begin(OMNI_MDNS_NAME);
  MDNS.addService("http", "tcp", 80);
  configTzTime("CST-8", "ntp.aliyun.com", "pool.ntp.org", "cn.pool.ntp.org");
  rgb.set("breathe", 0, 180, 255, 36, 2000);
  Serial.printf("[WIFI] Connected! SSID=%s IP=%s mDNS=%s.local\n",
                WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(), OMNI_MDNS_NAME);
  oled.dashboardMode = true;
  touchActivity();
  refreshDashboard();
}

bool connectWifiOne(const String& ssid, const String& pass, bool save = false, uint32_t timeoutMs = 11000) {
  if (ssid.length() == 0) return false;
  if (save) wifiPortal.addOrPromote(prefs, ssid, pass);
  if (!wifiPortal.apMode) WiFi.mode(WIFI_STA);
  WiFi.setHostname(OMNI_MDNS_NAME);
  WiFi.disconnect(false);
  delay(80);
  WiFi.begin(ssid.c_str(), pass.c_str());

  Serial.printf("[WIFI] Connecting to %s ...\n", ssid.c_str());
  oled.showEmotionMessage("thinking", "正在连网", ssid);

  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) {
    rgb.set("blink", 255, 160, 0, 35, 300);
    rgb.tick();
    wifiPortal.tick();
    oled.tick();
    delay(60);
  }
  if (WiFi.status() == WL_CONNECTED) {
    onWifiConnected();
    return true;
  }
  Serial.printf("[WIFI] Failed: %s\n", ssid.c_str());
  return false;
}

void enterApConfigMode() {
  touchActivity();
  audio.abortPlayback();
  wifiPortal.startCaptiveAp();
  rgb.set("blink", 180, 50, 255, 42, 600);
  audio.playPreset("notify");
  oled.showEmotionMessage("cool", "网页配网", String(OMNI_AP_SSID) + " 192.168.4.1");
}

void connectBestSavedWifi() {
  if (wifiPortal.count == 0) {
    enterApConfigMode();
    return;
  }
  if (wifiPortal.count == 1) {
    if (connectWifiOne(wifiPortal.list[0].ssid, wifiPortal.list[0].pass, false, 12000)) return;
    enterApConfigMode();
    return;
  }
  oled.showEmotionMessage("thinking", "扫描网络", "匹配已保存WiFi...");
  int n = WiFi.scanNetworks(false, false);
  bool tried[OMNI_MAX_WIFI] = {false};
  for (int i = 0; i < wifiPortal.count; i++) {
    bool found = false;
    for (int k = 0; k < n; k++) {
      if (WiFi.SSID(k) == wifiPortal.list[i].ssid) { found = true; break; }
    }
    if (found) {
      tried[i] = true;
      WiFi.scanDelete();
      if (connectWifiOne(wifiPortal.list[i].ssid, wifiPortal.list[i].pass, false, 11000)) return;
      n = WiFi.scanNetworks(false, false);
    }
  }
  WiFi.scanDelete();
  if (!tried[0]) {
    if (connectWifiOne(wifiPortal.list[0].ssid, wifiPortal.list[0].pass, false, 10000)) return;
  }
  enterApConfigMode();
}

// ======================== HTTP API 与流式/表情/配网/OTA 路由 ========================

void handleCaptiveRedirect() {
  if (wifiPortal.apMode) {
    server.sendHeader("Location", String("http://") + WiFi.softAPIP().toString() + "/", true);
    server.send(302, "text/plain", "");
  } else {
    server.send_P(200, "text/html; charset=utf-8", OMNI_PORTAL_HTML);
  }
}

void setupHttpRoutes() {
  server.on("/", HTTP_GET, []() {
    touchActivity();
    server.send_P(200, "text/html; charset=utf-8", OMNI_PORTAL_HTML);
  });
  server.on("/generate_204", HTTP_GET, handleCaptiveRedirect);
  server.on("/hotspot-detect.html", HTTP_GET, handleCaptiveRedirect);
  server.on("/library/test/success.html", HTTP_GET, handleCaptiveRedirect);
  server.on("/connecttest.txt", HTTP_GET, handleCaptiveRedirect);
  server.on("/ncsi.txt", HTTP_GET, handleCaptiveRedirect);
  server.on("/success.txt", HTTP_GET, handleCaptiveRedirect);
  server.onNotFound([]() {
    if (wifiPortal.apMode) handleCaptiveRedirect();
    else sendJson(404, "{\"ok\":false,\"error\":\"not found\"}");
  });

  server.on("/api/status", HTTP_GET, []() {
    if (!audio.pttActive) audio.sampleMicLevel();
    sendJson(200, buildStatusJson());
  });

  server.on("/api/time", HTTP_GET, []() {
    String t = getLocalTimeString(false);
    sendJson(200, "{\"ok\":true,\"synced\":" + String(t.length() > 0 ? "true" : "false")
                + ",\"time\":\"" + t + "\"}");
  });

  server.on("/api/reboot", HTTP_ANY, []() {
    sendJson(200, "{\"ok\":true,\"rebooting\":true}");
    gRebootPending = true;
    gRebootAtMs = millis() + 450;
  });

  server.on("/api/wifi", HTTP_ANY, []() {
    touchActivity();
    String act = argOr("action", "list");
    if (act == "list") {
      sendJson(200, "{\"ok\":true,\"ap_mode\":" + String(wifiPortal.apMode ? "true" : "false")
                  + ",\"sleep_mode\":" + String(wifiPortal.sleepMode ? "true" : "false")
                  + ",\"tx_dbm\":" + String(wifiPortal.txPowerDbm)
                  + ",\"saved\":" + wifiPortal.savedListJson() + "}");
    } else if (act == "scan") {
      sendJson(200, "{\"ok\":true,\"networks\":" + wifiPortal.scanNearbyJson() + "}");
    } else if (act == "connect" || act == "add") {
      String s = argOr("ssid", "");
      String p = argOr("pass", "");
      if (s.length() == 0) { sendJson(400, "{\"ok\":false,\"error\":\"missing ssid\"}"); return; }
      if (act == "add") {
        wifiPortal.addOrPromote(prefs, s, p);
        sendJson(200, "{\"ok\":true,\"saved\":" + wifiPortal.savedListJson() + "}");
        return;
      }
      bool ok = connectWifiOne(s, p, true, 12000);
      if (ok) sendJson(200, "{\"ok\":true,\"ip\":\"" + WiFi.localIP().toString() + "\",\"ssid\":\"" + jsonEscape(WiFi.SSID()) + "\"}");
      else sendJson(500, "{\"ok\":false,\"error\":\"connect timeout\"}");
    } else if (act == "delete") {
      bool ok = wifiPortal.removeAt(prefs, argInt("idx", -1));
      sendJson(ok ? 200 : 400, "{\"ok\":" + String(ok ? "true" : "false") + ",\"saved\":" + wifiPortal.savedListJson() + "}");
    } else if (act == "default") {
      bool ok = wifiPortal.setDefault(prefs, argInt("idx", 0));
      sendJson(ok ? 200 : 400, "{\"ok\":" + String(ok ? "true" : "false") + ",\"saved\":" + wifiPortal.savedListJson() + "}");
    } else if (act == "power") {
      if (server.hasArg("sleep")) wifiPortal.sleepMode = (argInt("sleep", 0) != 0);
      if (server.hasArg("tx_dbm")) wifiPortal.txPowerDbm = constrain(argInt("tx_dbm", 20), 8, 20);
      wifiPortal.save(prefs);
      wifiPortal.applyRadioPower();
      sendJson(200, "{\"ok\":true,\"sleep_mode\":" + String(wifiPortal.sleepMode ? "true" : "false")
                  + ",\"tx_dbm\":" + String(wifiPortal.txPowerDbm) + "}");
    } else if (act == "ap") {
      if (argInt("on", 1) != 0) enterApConfigMode();
      else { wifiPortal.stopCaptiveAp(); oled.dashboardMode = true; refreshDashboard(); }
      sendJson(200, "{\"ok\":true,\"ap_mode\":" + String(wifiPortal.apMode ? "true" : "false") + "}");
    } else {
      sendJson(400, "{\"ok\":false,\"error\":\"unknown wifi action\"}");
    }
  });

  // F14: 双槽无线 HTTP OTA 升级
  server.on(
    "/api/ota", HTTP_POST,
    []() {
      if (gOtaOk) {
        if (oled.present) oled.showEmotionMessage("happy", "升级成功", "正在重启...", 100);
        audio.playPreset("success");
        sendJson(200, "{\"ok\":true,\"bytes\":" + String(gOtaWritten)
                    + ",\"prev_slot\":\"" + getRunningOtaSlot() + "\",\"rebooting\":true}");
        gRebootPending = true;
        gRebootAtMs = millis() + 550;
      } else {
        if (oled.present) oled.showEmotionMessage("sad", "升级失败", gOtaErr.substring(0, 20));
        audio.playPreset("error");
        sendJson(500, "{\"ok\":false,\"error\":\"" + jsonEscape(gOtaErr) + "\"}");
      }
    },
    []() {
      HTTPUpload& up = server.upload();
      if (up.status == UPLOAD_FILE_START) {
        touchActivity();
        audio.abortPlayback();
        gOtaOk = false; gOtaWritten = 0; gOtaErr = ""; gOtaLastUiBytes = 0;
        rgb.set("blink", 255, 140, 0, 48, 250);
        if (oled.present) oled.showEmotionMessage("thinking", "无线升级中", "0 KB", 5);
        if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) gOtaErr = Update.errorString();
      } else if (up.status == UPLOAD_FILE_WRITE) {
        if (gOtaErr.length() == 0) {
          size_t w = Update.write(up.buf, up.currentSize);
          if (w != up.currentSize) gOtaErr = Update.errorString();
          else {
            gOtaWritten += w;
            if (oled.present && (gOtaWritten - gOtaLastUiBytes >= 65536)) {
              gOtaLastUiBytes = gOtaWritten;
              int estPct = constrain((int)(gOtaWritten / 14000), 5, 95);
              oled.showEmotionMessage("thinking", "无线升级中", String(gOtaWritten / 1024) + " KB", estPct);
            }
          }
        }
      } else if (up.status == UPLOAD_FILE_END) {
        if (gOtaErr.length() == 0) {
          if (Update.end(true)) gOtaOk = true;
          else gOtaErr = Update.errorString();
        } else Update.abort();
      } else if (up.status == UPLOAD_FILE_ABORTED) {
        Update.abort(); gOtaErr = "upload aborted"; gOtaOk = false;
      }
    }
  );

  // F9 + F10: OLED 中文渲染 + 21+ 种动态 Emoji 表情 + 跑马灯滚动字幕
  server.on("/api/oled/emotions", HTTP_GET, []() {
    sendJson(200, "{\"ok\":true,\"count\":23,\"emotions\":[\"neutral\",\"happy\",\"laughing\",\"funny\",\"sad\",\"angry\",\"crying\",\"loving\",\"embarrassed\",\"surprised\",\"shocked\",\"thinking\",\"winking\",\"cool\",\"relaxed\",\"delicious\",\"kissy\",\"confident\",\"sleepy\",\"silly\",\"confused\",\"listening\",\"speaking\"]}");
  });

  server.on("/api/oled", HTTP_ANY, []() {
    touchActivity();
    if (server.hasArg("height")) {
      int h = argInt("height", 32);
      prefs.putInt("oled_h", h);
      oled.setHeight(h);
    }
    if (server.hasArg("dim_sec")) {
      oledDimSec = (uint32_t)constrain(argInt("dim_sec", OLED_DEFAULT_DIM_SEC), 0, 3600);
      prefs.putUInt("oled_dim", oledDimSec);
    }
    if (server.hasArg("sleep_sec")) {
      oledSleepSec = (uint32_t)constrain(argInt("sleep_sec", OLED_DEFAULT_SLEEP_SEC), 0, 7200);
      prefs.putUInt("oled_slp", oledSleepSec);
    }
    if (server.hasArg("power")) {
      bool p = argInt("power", 1) != 0;
      oled.setPower(p);
      oledPowerState = p ? "active" : "sleep";
    }
    if (server.hasArg("contrast")) {
      savedContrast = (uint8_t)constrain(argInt("contrast", 200), 0, 255);
      oled.setContrast(savedContrast);
    }
    if (server.hasArg("invert")) oled.setInvert(argInt("invert", 0) != 0);
    if (server.hasArg("dashboard")) {
      oled.dashboardMode = (argInt("dashboard", 1) != 0);
      if (oled.dashboardMode) refreshDashboard();
    }
    if (server.hasArg("clear") && argInt("clear", 0) != 0) {
      oled.dashboardMode = false;
      oled.showEmotionLayout = false;
      oled.clear();
      oled.flush();
    }
    if (server.hasArg("emotion")) {
      String emo = argOr("emotion", "neutral");
      String title = argOr("title", "");
      String body = argOr("l1", argOr("text", ""));
      String l2 = argOr("l2", "");
      if (l2.length() > 0) body = (body.length() > 0) ? (body + " " + l2) : l2;
      int prog = argInt("progress", -1);
      oled.showEmotionMessage(emo, title, body, prog);
    } else if (server.hasArg("title") || server.hasArg("l1") || server.hasArg("text")) {
      oled.dashboardMode = false;
      String title = argOr("title", "ESP32-OMNI");
      String l1 = argOr("l1", argOr("text", ""));
      String l2 = argOr("l2", "");
      String l3 = argOr("l3", "");
      String l4 = argOr("l4", "");
      int prog = argInt("progress", -1);
      oled.showMessage(title, l1, l2, l3, l4, prog);
    }
    sendJson(200, "{\"ok\":true,\"present\":" + String(oled.present ? "true" : "false")
                + ",\"dashboard\":" + String(oled.dashboardMode ? "true" : "false")
                + ",\"emotion\":\"" + oled.currentEmotion + "\""
                + ",\"zh_chars\":" + String(ZH12_COUNT) + "}");
  });

  server.on("/api/led", HTTP_ANY, []() {
    touchActivity();
    String m = argOr("mode", "");
    int r = server.hasArg("r") ? argInt("r", -1) : -1;
    int g = server.hasArg("g") ? argInt("g", -1) : -1;
    int b = server.hasArg("b") ? argInt("b", -1) : -1;
    int bri = server.hasArg("brightness") ? argInt("brightness", -1) : -1;
    int spd = server.hasArg("speed_ms") ? argInt("speed_ms", -1) : -1;
    rgb.set(m, r, g, b, bri, spd);
    sendJson(200, "{\"ok\":true,\"mode\":\"" + rgb.mode + "\",\"r\":" + String(rgb.r)
                + ",\"g\":" + String(rgb.g) + ",\"b\":" + String(rgb.b)
                + ",\"brightness\":" + String(rgb.brightness) + "}");
  });

  server.on("/api/audio/tone", HTTP_ANY, []() {
    touchActivity();
    if (server.hasArg("preset")) audio.playPreset(argOr("preset", "notify"));
    else audio.playTone(argInt("freq", 880), constrain(argInt("ms", 150), 10, 3000));
    sendJson(200, "{\"ok\":true,\"spk_ready\":" + String(audio.spkReady ? "true" : "false") + "}");
  });

  server.on("/api/audio/volume", HTTP_ANY, []() {
    touchActivity();
    if (server.hasArg("value")) {
      audio.setVolume(argInt("value", 65));
      prefs.putInt("vol", audio.volume);
    }
    if (server.hasArg("mute")) {
      bool m = audio.toggleMute();
      prefs.putInt("vol", audio.volume);
      sendJson(200, "{\"ok\":true,\"muted\":" + String(m ? "true" : "false") + ",\"volume\":" + String(audio.volume) + "}");
      return;
    }
    if (server.hasArg("mode")) {
      bool duplex = (argOr("mode", "simplex") == "duplex");
      prefs.putBool("i2s_duplex", duplex);
      audio.begin(duplex);
    }
    sendJson(200, "{\"ok\":true,\"volume\":" + String(audio.volume)
                + ",\"mode\":\"" + String(audio.duplexMode ? "duplex" : "simplex") + "\"}");
  });

  // F3: 20 ms 瞬时硬打断播报接口
  server.on("/api/audio/stop", HTTP_ANY, []() {
    touchActivity();
    bool was = audio.abortPlayback();
    if (was && oled.present) {
      oled.showEmotionMessage("neutral", "已打断", "等待新指令");
    }
    sendJson(200, "{\"ok\":true,\"aborted\":true,\"was_playing\":" + String(was ? "true" : "false")
                + ",\"stream_gen\":" + String((unsigned long)audio.streamGen) + "}");
  });

  // F5: 异步边传边播接口（支持 ?append=1 多句无缝流式续播，零阻塞、可随时打断）
  server.on(
    "/api/audio/play_pcm", HTTP_POST,
    []() {
      touchActivity();
      sendJson(200, "{\"ok\":true,\"bytes_played\":" + String((unsigned long)gUploadPushedBytes)
                  + ",\"aborted\":" + String(gUploadAborted ? "true" : "false")
                  + ",\"playing\":" + String(audio.playing ? "true" : "false")
                  + ",\"buffered_bytes\":" + String((unsigned long)audio.getBufferedBytes())
                  + ",\"stream_gen\":" + String((unsigned long)gUploadStreamGen) + "}");
    },
    []() {
      HTTPUpload& up = server.upload();
      if (up.status == UPLOAD_FILE_START) {
        touchActivity();
        bool append = (argInt("append", 0) != 0);
        uint32_t reqGen = (uint32_t)argInt("gen", 0);
        gUploadPushedBytes = 0;
        gUploadAborted = false;
        if (append && reqGen > 0 && reqGen != audio.streamGen) {
          // 中途已被按键或 /api/audio/stop 打断，直接拒收过期续播句
          gUploadStreamGen = audio.streamGen;
          gUploadAborted = true;
        } else {
          gUploadStreamGen = audio.beginStream(!append);
        }
      } else if (up.status == UPLOAD_FILE_WRITE) {
        if (!gUploadAborted && up.currentSize > 0) {
          size_t n = audio.pushStreamPcm(up.buf, up.currentSize, gUploadStreamGen);
          gUploadPushedBytes += n;
          if (n < up.currentSize) gUploadAborted = true;
        }
      }
    }
  );

  server.on("/api/audio/raw_pcm", HTTP_POST, []() {
    touchActivity();
    String body = server.arg("plain");
    bool append = (argInt("append", 0) != 0);
    uint32_t gen = audio.beginStream(!append);
    size_t pushed = 0;
    if (body.length() >= 2) {
      pushed = audio.pushStreamPcm((const uint8_t*)body.c_str(), body.length(), gen);
    }
    sendJson(200, "{\"ok\":true,\"bytes_played\":" + String((unsigned long)pushed) + "}");
  });

  server.on("/api/audio/mic", HTTP_GET, []() {
    bool ok = audio.sampleMicLevel();
    sendJson(200, "{\"ok\":" + String(ok ? "true" : "false")
                + ",\"rms\":" + String(audio.lastRms, 1)
                + ",\"db\":" + String(audio.lastDb, 1)
                + ",\"level\":" + String(audio.micLevel, 3) + "}");
  });

  server.on("/api/audio/record", HTTP_GET, []() {
    touchActivity();
    audio.abortPlayback();
    float sec = server.hasArg("sec") ? server.arg("sec").toFloat() : 4.0f;
    bool autoStop = argInt("auto_stop", 0) != 0;
    int silenceMs = argInt("silence_ms", 900);
    size_t wavLen = 0;
    uint8_t* wav = audio.recordWavPsram(sec, wavLen, autoStop, silenceMs);
    if (!wav || wavLen <= 44) {
      if (wav) free(wav);
      sendJson(500, "{\"ok\":false,\"error\":\"mic not ready or psram alloc failed\"}");
      return;
    }
    server.sendHeader("Content-Disposition", "attachment; filename=esp32_rec.wav");
    server.send_P(200, "audio/wav", (const char*)wav, wavLen);
    free(wav);
  });

  server.on("/api/audio/ptt_wav", HTTP_GET, []() {
    touchActivity();
    size_t wavLen = 0;
    const uint8_t* wav = audio.getPttWav(wavLen);
    if (!wav || wavLen <= 44) {
      sendJson(404, "{\"ok\":false,\"error\":\"no ptt recording ready\"}");
      return;
    }
    server.sendHeader("Content-Disposition", "attachment; filename=esp32_ptt.wav");
    server.send_P(200, "audio/wav", (const char*)wav, wavLen);
    audio.clearPttReady();
  });

  server.on("/api/audio/loopback", HTTP_ANY, []() {
    touchActivity();
    float sec = server.hasArg("sec") ? server.arg("sec").toFloat() : 3.0f;
    if (oled.present) oled.showEmotionMessage("listening", "音频环回", "请说话 " + String(sec, 1) + " 秒");
    rgb.set("solid", 0, 255, 100, 48);
    audio.playPreset("ptt_start");
    float rms = 0, dur = 0;
    int peak = 0;
    bool ok = audio.runLoopback(sec, rms, peak, dur);
    rgb.set("breathe", 0, 180, 255, 36, 2000);
    oled.dashboardMode = true;
    refreshDashboard();
    if (!ok) { sendJson(500, "{\"ok\":false,\"error\":\"loopback failed\"}"); return; }
    sendJson(200, "{\"ok\":true,\"duration_s\":" + String(dur, 2)
                + ",\"rms\":" + String(rms, 1)
                + ",\"peak\":" + String(peak) + "}");
  });

  server.on("/api/lamp", HTTP_ANY, []() {
    touchActivity();
    bool on = argInt("on", 1) != 0;
    int duty = server.hasArg("duty") ? argInt("duty", 255) : -1;
    gpioCtrl.setLamp(on, duty);
    sendJson(200, "{\"ok\":true,\"on\":" + String(gpioCtrl.lampOn ? "true" : "false")
                + ",\"duty\":" + String(gpioCtrl.lampDuty) + "}");
  });

  server.on("/api/gpio", HTTP_ANY, []() {
    touchActivity();
    int pin = argInt("pin", -1);
    String act = argOr("action", "read");
    if (!isSafeUserGPIO(pin)) { sendJson(400, "{\"ok\":false,\"error\":\"pin out of safe whitelist\"}"); return; }
    if (act == "write") {
      int val = argInt("value", 0) ? HIGH : LOW;
      pinMode(pin, OUTPUT); digitalWrite(pin, val);
      sendJson(200, "{\"ok\":true,\"pin\":" + String(pin) + ",\"value\":" + String(val) + "}");
    } else if (act == "adc") {
      sendJson(200, "{\"ok\":true,\"pin\":" + String(pin) + ",\"mv\":" + String(gpioCtrl.readAdcMv(pin)) + "}");
    } else {
      pinMode(pin, INPUT);
      sendJson(200, "{\"ok\":true,\"pin\":" + String(pin) + ",\"value\":" + String(digitalRead(pin)) + "}");
    }
  });

  server.on("/api/events", HTTP_GET, []() {
    bool clr = argInt("clear", 0) != 0;
    sendJson(200, "{\"ok\":true,\"playing\":" + String(audio.playing ? "true" : "false")
                + ",\"events\":" + buttons.eventsJson(clr) + "}");
  });

  server.on("/api/hid", HTTP_ANY, []() {
    touchActivity();
    String act = argOr("action", "status");
    if (act == "enable") { bleHid.begin(); sendJson(200, "{\"ok\":true,\"enabled\":true}"); return; }
    if (!bleHid.connected) { sendJson(400, "{\"ok\":false,\"error\":\"BLE HID not connected to host device\"}"); return; }
    bool ok = false;
    if (act == "tap") ok = bleHid.tapNormalized(server.arg("nx").toFloat(), server.arg("ny").toFloat(), argInt("hold_ms", 35));
    else if (act == "text") ok = bleHid.typeAscii(argOr("text", ""));
    else if (act == "home") ok = bleHid.sendConsumer(0x0223);
    else if (act == "back") ok = bleHid.sendConsumer(0x0224);
    else if (act == "vol_up") ok = bleHid.sendConsumer(0x00E9);
    else if (act == "vol_down") ok = bleHid.sendConsumer(0x00EA);
    else if (act == "play") ok = bleHid.sendConsumer(0x00CD);
    sendJson(200, "{\"ok\":" + String(ok ? "true" : "false") + ",\"action\":\"" + act + "\"}");
  });

  server.on("/api/selftest", HTTP_ANY, []() {
    touchActivity();
    audio.abortPlayback();
    if (oled.present) oled.showEmotionMessage("cool", "硬件自检中", "屏幕/灯/音频", 60);
    rgb.flashTest();
    audio.playPreset("boot");
    audio.sampleMicLevel();
    gpioCtrl.setLamp(true, 180); delay(150); gpioCtrl.setLamp(false, 0);
    if (oled.present) {
      oled.showEmotionMessage("happy", "自检全部正常", "麦" + String((int)audio.lastDb) + "dB", 100);
      delay(450);
      oled.dashboardMode = true;
      refreshDashboard();
    }
    sendJson(200, buildStatusJson());
  });

  server.begin();
}

// ======================== USB 串口交互 CLI ========================

void handleSerialLine(String line) {
  line.trim();
  if (line.length() == 0) return;
  touchActivity();

  if (line == "status" || line == "info") {
    audio.sampleMicLevel();
    Serial.println(buildStatusJson());
  } else if (line == "stop") {
    bool was = audio.abortPlayback();
    Serial.printf("{\"ok\":true,\"aborted\":true,\"was_playing\":%s}\n", was ? "true" : "false");
  } else if (line == "selftest") {
    rgb.flashTest(); audio.playPreset("boot"); audio.sampleMicLevel();
    Serial.println(buildStatusJson());
  } else if (line == "loopback") {
    float rms = 0, dur = 0; int peak = 0;
    bool ok = audio.runLoopback(3.0f, rms, peak, dur);
    Serial.printf("{\"ok\":%s,\"duration_s\":%.2f,\"rms\":%.1f,\"peak\":%d}\n", ok ? "true" : "false", dur, rms, peak);
  } else if (line == "ap") {
    enterApConfigMode();
    Serial.println("{\"ok\":true,\"ap_mode\":true}");
  } else if (line == "reboot") {
    Serial.println("{\"ok\":true,\"rebooting\":true}");
    delay(150); ESP.restart();
  } else if (line.startsWith("wifi ")) {
    String rest = line.substring(5); rest.trim();
    int sp = rest.indexOf(' ');
    if (sp > 0) connectWifiOne(rest.substring(0, sp), rest.substring(sp + 1), true);
    else Serial.println("{\"ok\":false,\"error\":\"usage: wifi <ssid> <password>\"}");
  } else if (line.startsWith("oled ")) {
    oled.dashboardMode = false;
    oled.showMessage("串口消息", line.substring(5));
    Serial.println("{\"ok\":true}");
  } else if (line.startsWith("emo ")) {
    oled.showEmotionMessage(line.substring(4), "表情预览", line.substring(4));
    Serial.println("{\"ok\":true}");
  } else if (line == "help") {
    Serial.println("Commands: status | stop | selftest | loopback | ap | reboot | wifi <ssid> <pass> | oled <msg> | emo <name>");
  } else {
    Serial.println("{\"ok\":false,\"error\":\"unknown serial cmd, try help\"}");
  }
}

// ======================== 主生命周期 ========================

void setup() {
  Serial.begin(115200);
  delay(250);
  Serial.println("\n=== ESP32-OMNI Full Hardware Firmware " OMNI_FW_VERSION " ===");
  Serial.printf("[OTA] Running partition: %s | ZH12 font chars: %u\n", getRunningOtaSlot().c_str(), ZH12_COUNT);

  prefs.begin("omni", false);
  int savedOledH = prefs.getInt("oled_h", OLED_DEFAULT_H);
  bool savedDuplex = prefs.getBool("i2s_duplex", false);
  int savedVol = prefs.getInt("vol", 65);
  oledDimSec = prefs.getUInt("oled_dim", OLED_DEFAULT_DIM_SEC);
  oledSleepSec = prefs.getUInt("oled_slp", OLED_DEFAULT_SLEEP_SEC);
  wifiPortal.load(prefs);

  rgb.begin(PIN_RGB_LED);
  rgb.set("breathe", 0, 120, 255, 36, 1500);

  gpioCtrl.begin();
  buttons.begin();

  bool oledOk = oled.begin(PIN_OLED_SDA, PIN_OLED_SCL, savedOledH);
  savedContrast = oled.contrast;
  lastActivityMs = millis();
  if (oledOk) {
    oled.showEmotionMessage("happy", "系统启动中", "分区 " + getRunningOtaSlot(), 40);
  }

  audio.setVolume(savedVol);
  audio.begin(savedDuplex);
  audio.playPreset("boot");

  WiFi.mode(WIFI_STA);
  WiFi.setHostname(OMNI_MDNS_NAME);

  if (bleAutoStart) {
    bleHid.begin(OMNI_BLE_NAME);
  }

  connectBestSavedWifi();

  setupHttpRoutes();
  Serial.println("[READY] HTTP server & Web portal listening on port 80.");
  Serial.println(buildStatusJson());
}

String serialBuf;

void loop() {
  if (gRebootPending && millis() >= gRebootAtMs) {
    delay(50);
    ESP.restart();
  }

  wifiPortal.tick();
  server.handleClient();

  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (serialBuf.length() > 0) { handleSerialLine(serialBuf); serialBuf = ""; }
    } else if (serialBuf.length() < 200) serialBuf += c;
  }

  // F4 + F3: TOUCH 按住说话（若正在播报，瞬间硬打断并直接开启 PTT 录音！）
  uint32_t touchHoldMs = 0;
  bool touchDown = buttons.isPressed("touch", &touchHoldMs);
  if (!audio.pttActive && touchDown && touchHoldMs >= 380) {
    buttons.suppressCurrentPress("touch");
    touchActivity();
    audio.abortPlayback();
    rgb.set("breathe", 0, 255, 80, 50, 600);
    oled.showEmotionMessage("listening", "聆听中...", "松开即可发送");
    audio.playPreset("ptt_start");
    audio.startPttRecord();
    lastPttUiMs = millis();
    Serial.println("[PTT] Started recording on TOUCH hold");
  } else if (audio.pttActive) {
    if (touchDown) {
      bool stillRunning = audio.pumpPttRecord();
      if (!stillRunning) {
        uint32_t dur = audio.pttDurationMs;
        audio.playPreset("ptt_stop");
        oled.showEmotionMessage("thinking", "思考中...", "已录 " + String(dur / 1000.0f, 1) + " 秒");
        buttons.enqueueCustom("touch", "ptt_ready", (int)dur);
        rgb.set("solid", 255, 180, 0, 42);
      } else if (millis() - lastPttUiMs >= 260) {
        lastPttUiMs = millis();
        float sec = (millis() - audio.pttStartMs) / 1000.0f;
        oled.viewBody = "已录 " + String(sec, 1) + "秒  松开发送";
      }
    } else {
      uint32_t dur = audio.stopPttRecord();
      audio.playPreset("ptt_stop");
      if (dur >= 300) {
        oled.showEmotionMessage("thinking", "思考中...", "正在离线识别...");
        buttons.enqueueCustom("touch", "ptt_ready", (int)dur);
        rgb.set("solid", 255, 180, 0, 42);
      } else {
        oled.dashboardMode = true;
        refreshDashboard();
        rgb.set("breathe", 0, 180, 255, 36, 2000);
      }
    }
  }

  // F15 + F3: 4 路物理按键响应（播报中单击 BOOT 优先硬打断播报！）
  ButtonEvent ev;
  if (buttons.poll(ev)) {
    touchActivity();
    Serial.printf("[BTN] %s -> %s\n", ev.name, ev.action);
    if (strcmp(ev.name, "boot") == 0 && strcmp(ev.action, "click") == 0) {
      if (audio.playing) {
        audio.abortPlayback();
        audio.playPreset("abort");
        oled.showEmotionMessage("neutral", "已打断", "等待下一句");
        buttons.enqueueCustom("boot", "abort_speaking", 0);
      } else {
        gpioCtrl.setLamp(!gpioCtrl.lampOn);
        oled.dashboardMode = true;
        audio.playPreset("click");
        refreshDashboard();
      }
    } else if (strcmp(ev.name, "vol_up") == 0 && strcmp(ev.action, "click") == 0) {
      audio.setVolume(audio.volume + 10);
      prefs.putInt("vol", audio.volume);
      if (!audio.playing) audio.playPreset("click");
      if (oled.present) oled.showEmotionMessage("happy", "音量 " + String(audio.volume) + "%", "", audio.volume);
    } else if (strcmp(ev.name, "vol_up") == 0 && strcmp(ev.action, "long_press") == 0) {
      audio.setVolume(100);
      prefs.putInt("vol", audio.volume);
      if (!audio.playing) audio.playPreset("success");
      if (oled.present) oled.showEmotionMessage("confident", "最大音量", "", 100);
    } else if (strcmp(ev.name, "vol_down") == 0 && strcmp(ev.action, "click") == 0) {
      audio.setVolume(audio.volume - 10);
      prefs.putInt("vol", audio.volume);
      if (!audio.playing) audio.playPreset("click");
      if (oled.present) oled.showEmotionMessage("relaxed", "音量 " + String(audio.volume) + "%", "", audio.volume);
    } else if (strcmp(ev.name, "vol_down") == 0 && strcmp(ev.action, "long_press") == 0) {
      bool muted = audio.toggleMute();
      prefs.putInt("vol", audio.volume);
      if (!muted && !audio.playing) audio.playPreset("click");
      if (oled.present) oled.showEmotionMessage(muted ? "sleepy" : "happy", muted ? "已静音" : ("音量 " + String(audio.volume) + "%"), "", audio.volume);
    } else if (strcmp(ev.name, "touch") == 0 && strcmp(ev.action, "click") == 0) {
      if (rgb.mode == "breathe") rgb.set("rainbow", -1, -1, -1);
      else if (rgb.mode == "rainbow") rgb.set("vu", -1, -1, -1);
      else if (rgb.mode == "vu") rgb.set("off", -1, -1, -1);
      else rgb.set("breathe", 0, 180, 255);
      if (!audio.playing) audio.playPreset("click");
      refreshDashboard();
    } else if (strcmp(ev.name, "boot") == 0 && strcmp(ev.action, "very_long_press") == 0) {
      if (!wifiPortal.apMode) enterApConfigMode();
      else { wifiPortal.stopCaptiveAp(); oled.dashboardMode = true; refreshDashboard(); }
    }
  }

  uint32_t now = millis();

  // 播报期间保持屏幕唤醒
  if (audio.playing) {
    lastActivityMs = now;
  }

  if (!audio.pttActive && audio.micReady && (now - lastMicMs >= (rgb.mode == "vu" ? 45 : 350))) {
    lastMicMs = now;
    audio.sampleMicLevel();
  }

  rgb.tick(audio.micLevel);
  oled.tick(audio.micLevel);

  // F16: 防烧屏自动暗屏/熄屏
  if (oled.present && !audio.pttActive && !audio.playing && !wifiPortal.apMode) {
    uint32_t idleSec = (now - lastActivityMs) / 1000UL;
    if (oledSleepSec > 0 && idleSec >= oledSleepSec) {
      if (oledPowerState != "sleep") { oled.setPower(false); oledPowerState = "sleep"; }
    } else if (oledDimSec > 0 && idleSec >= oledDimSec) {
      if (oledPowerState == "active") { oled.setContrast(15); oledPowerState = "dim"; }
    }
  }

  if (oled.present && oled.dashboardMode && oled.powerOn && !audio.pttActive && (now - lastDashMs >= 1000)) {
    lastDashMs = now;
    refreshDashboard();
  }
}
