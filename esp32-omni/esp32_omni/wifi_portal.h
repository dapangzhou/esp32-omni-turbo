#pragma once
/**
 * wifi_portal.h — 多 Wi-Fi 记忆管理 + 自动故障切换 + SoftAP Captive Portal 网页配网与管理台
 *
 * 覆盖第一档原版能力：
 * - F11: 无电脑 SoftAP 配网热点（ESP32-Omni-Setup）+ DNS 强制弹窗 + 附近 Wi-Fi 扫描网页；
 * - F12: 最多保存 5 组 Wi-Fi，开机自动匹配在线信号并支持设为首选/删除，无缝兼容旧单组 NVS；
 * - F13: Wi-Fi 省电模式（Modem Sleep）与最大发射功率（8..20 dBm）持久化配置；
 * - F14: 网页端直传 .bin 固件的无线 OTA 入口（复用主程序 /api/ota）。
 */

#include <Arduino.h>
#include <WiFi.h>
#include <DNSServer.h>
#include <Preferences.h>
#include <esp_wifi.h>
#include "hw_config.h"

struct SavedWifi {
  String ssid;
  String pass;
};

class WifiPortalManager {
 public:
  SavedWifi list[OMNI_MAX_WIFI];
  int count = 0;

  bool apMode = false;
  bool sleepMode = false;
  int txPowerDbm = 20; // 8..20 dBm

  void load(Preferences& prefs) {
    sleepMode = prefs.getBool("wifi_sleep", false);
    txPowerDbm = constrain(prefs.getInt("wifi_tx", 20), 8, 20);
    count = constrain(prefs.getInt("wifi_n", 0), 0, OMNI_MAX_WIFI);

    for (int i = 0; i < count; i++) {
      list[i].ssid = prefs.getString(("w_s" + String(i)).c_str(), "");
      list[i].pass = prefs.getString(("w_p" + String(i)).c_str(), "");
    }
    // 清理空项
    int w = 0;
    for (int i = 0; i < count; i++) {
      if (list[i].ssid.length() > 0) {
        if (w != i) list[w] = list[i];
        w++;
      }
    }
    count = w;

    // 兼容旧版单组 ssid/pass，自动迁移到第 0 条
    if (count == 0) {
      String oldSsid = prefs.getString("ssid", "");
      String oldPass = prefs.getString("pass", "");
      if (oldSsid.length() > 0) {
        list[0] = {oldSsid, oldPass};
        count = 1;
        save(prefs);
      }
    }
  }

  void save(Preferences& prefs) {
    prefs.putInt("wifi_n", count);
    for (int i = 0; i < OMNI_MAX_WIFI; i++) {
      String ks = "w_s" + String(i);
      String kp = "w_p" + String(i);
      if (i < count) {
        prefs.putString(ks.c_str(), list[i].ssid);
        prefs.putString(kp.c_str(), list[i].pass);
      } else {
        prefs.remove(ks.c_str());
        prefs.remove(kp.c_str());
      }
    }
    // 同步维护旧键向后兼容
    if (count > 0) {
      prefs.putString("ssid", list[0].ssid);
      prefs.putString("pass", list[0].pass);
    }
    prefs.putBool("wifi_sleep", sleepMode);
    prefs.putInt("wifi_tx", txPowerDbm);
  }

  // 新增或更新某 Wi-Fi 并置于最高优先级（索引 0）
  void addOrPromote(Preferences& prefs, const String& ssid, const String& pass) {
    if (ssid.length() == 0) return;
    int existing = -1;
    for (int i = 0; i < count; i++) {
      if (list[i].ssid == ssid) { existing = i; break; }
    }
    if (existing >= 0) {
      for (int i = existing; i > 0; i--) list[i] = list[i - 1];
      list[0] = {ssid, pass};
    } else {
      int limit = min(count, OMNI_MAX_WIFI - 1);
      for (int i = limit; i > 0; i--) list[i] = list[i - 1];
      list[0] = {ssid, pass};
      if (count < OMNI_MAX_WIFI) count++;
    }
    save(prefs);
  }

  bool removeAt(Preferences& prefs, int idx) {
    if (idx < 0 || idx >= count) return false;
    for (int i = idx; i < count - 1; i++) list[i] = list[i + 1];
    count--;
    save(prefs);
    return true;
  }

  bool setDefault(Preferences& prefs, int idx) {
    if (idx <= 0 || idx >= count) return idx == 0 && count > 0;
    SavedWifi chosen = list[idx];
    for (int i = idx; i > 0; i--) list[i] = list[i - 1];
    list[0] = chosen;
    save(prefs);
    return true;
  }

  void applyRadioPower() {
    WiFi.setSleep(sleepMode);
    int8_t qdbm = (int8_t)constrain(txPowerDbm * 4, 32, 80);
    esp_wifi_set_max_tx_power(qdbm);
  }

  void startCaptiveAp() {
    apMode = true;
    WiFi.mode(WIFI_AP_STA);
    WiFi.softAP(OMNI_AP_SSID);
    delay(120);
    dns_.start(53, "*", WiFi.softAPIP());
    Serial.printf("[AP] SoftAP started: SSID=%s IP=%s\n",
                  OMNI_AP_SSID, WiFi.softAPIP().toString().c_str());
  }

  void stopCaptiveAp() {
    if (!apMode) return;
    dns_.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    apMode = false;
    Serial.println("[AP] SoftAP stopped.");
  }

  void tick() {
    if (apMode) dns_.processNextRequest();
  }

  String savedListJson() const {
    String j = "[";
    for (int i = 0; i < count; i++) {
      if (i > 0) j += ",";
      j += "{\"idx\":" + String(i) + ",\"ssid\":\"" + escJson(list[i].ssid) + "\"}";
    }
    j += "]";
    return j;
  }

  // 扫描附近 2.4G Wi-Fi（去重并保留最强 RSSI，返回 JSON 数组）
  String scanNearbyJson() {
    int n = WiFi.scanNetworks(false, false);
    String j = "[";
    bool first = true;
    int shown = 0;
    for (int i = 0; i < n && shown < 18; i++) {
      String s = WiFi.SSID(i);
      if (s.length() == 0) continue;
      bool dup = false;
      for (int k = 0; k < i; k++) {
        if (WiFi.SSID(k) == s) { dup = true; break; }
      }
      if (dup) continue;
      if (!first) j += ",";
      first = false;
      j += "{\"ssid\":\"" + escJson(s)
         + "\",\"rssi\":" + String(WiFi.RSSI(i))
         + ",\"enc\":" + String(WiFi.encryptionType(i) != WIFI_AUTH_OPEN ? "true" : "false") + "}";
      shown++;
    }
    j += "]";
    WiFi.scanDelete();
    return j;
  }

  static String escJson(const String& s) {
    String out;
    out.reserve(s.length() + 4);
    for (size_t i = 0; i < s.length(); i++) {
      char c = s[i];
      if (c == '"') out += "\\\"";
      else if (c == '\\') out += "\\\\";
      else if ((uint8_t)c >= 32) out += c;
    }
    return out;
  }

 private:
  DNSServer dns_;
};

// 内置精简中英双语 Web 管理台（支持手机配网、多 Wi-Fi 管理、省电调优与无线 OTA 刷机）
static const char OMNI_PORTAL_HTML[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ESP32-Omni 控制台与无线配网</title>
<style>
:root{--bg:#0f172a;--card:#1e293b;--fg:#f1f5f9;--muted:#94a3b8;--pri:#38bdf8;--ok:#22c55e;--err:#ef4444;}
*{box-sizing:border-box}body{margin:0;padding:14px;background:var(--bg);color:var(--fg);font:14px/1.5 -apple-system,BlinkMacSystemFont,sans-serif}
.wrap{max-width:520px;margin:0 auto}h1{font-size:19px;margin:4px 0 12px;color:var(--pri)}
.card{background:var(--card);border-radius:12px;padding:14px;margin-bottom:12px;border:1px solid #334155}
h2{font-size:15px;margin:0 0 10px}label{display:block;color:var(--muted);font-size:12px;margin:8px 0 4px}
input[type=text],input[type=password],input[type=number],select{width:100%;padding:9px;border-radius:8px;border:1px solid #475569;background:#0f172a;color:#fff}
button{padding:9px 14px;border:0;border-radius:8px;background:var(--pri);color:#0f172a;font-weight:600;cursor:pointer;margin-top:8px}
button.sec{background:#334155;color:#fff}button.del{background:#7f1d1d;color:#fecaca;padding:4px 9px;font-size:12px;margin:0}
.row{display:flex;justify-content:space-between;align-items:center;padding:7px 8px;border-radius:8px;background:#0f172a;margin-top:6px;gap:8px}
.ssid{font-weight:600;word-break:break-all}.meta{font-size:12px;color:var(--muted)}.msg{margin-top:8px;font-size:13px;color:var(--ok)}
.err{color:var(--err)}.prog{height:8px;background:#0f172a;border-radius:4px;overflow:hidden;margin-top:8px}
.prog>div{height:100%;width:0;background:var(--pri);transition:width .2s}
</style>
</head>
<body>
<div class="wrap">
  <h1>ESP32-Omni 控制台</h1>
  <div class="card" id="statBox">正在读取设备状态...</div>

  <div class="card">
    <h2>1. Wi-Fi 连接与配网</h2>
    <button class="sec" onclick="scanWifi()">扫描附近 2.4G Wi-Fi</button>
    <div id="scanList"></div>
    <label>Wi-Fi 名称 (SSID)</label><input id="ssid" type="text" placeholder="点上方扫描结果或手动输入">
    <label>Wi-Fi 密码</label><input id="pass" type="password" placeholder="开放网络可留空">
    <button onclick="connectWifi()">保存并连接</button>
    <div class="msg" id="wifiMsg"></div>
  </div>

  <div class="card">
    <h2>2. 已保存多组 Wi-Fi（自动切换）</h2>
    <div id="savedList">加载中...</div>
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
    <label>Wi-Fi 省电模式 (Modem Sleep)</label>
    <select id="sleepMode"><option value="0">关闭（低延迟性能优先）</option><option value="1">开启（省电模式）</option></select>
    <label>Wi-Fi 最大发射功率 (8-20 dBm)</label>
    <input id="txDbm" type="number" min="8" max="20" value="20">
    <label>OLED 自动暗屏秒数 (0=关闭)</label>
    <input id="dimSec" type="number" min="0" max="3600" value="60">
    <label>OLED 自动熄屏秒数 (0=关闭)</label>
    <input id="sleepSec" type="number" min="0" max="7200" value="180">
    <button onclick="saveAdv()">保存高级设置</button>
    <button class="sec" onclick="rebootDev()">重启设备</button>
    <div class="msg" id="advMsg"></div>
  </div>
</div>
<script>
async function refresh(){
  try{
    const s=await (await fetch('/api/status')).json();
    document.getElementById('statBox').innerHTML=
      `<b>固件</b> ${s.version} | <b>OTA槽</b> ${s.ota_slot||'-'} | <b>时间</b> ${s.time||'未同步'}<br>`+
      `<b>Wi-Fi</b> ${s.wifi.connected?(s.wifi.ssid+' ('+s.wifi.ip+', '+s.wifi.rssi+'dBm)'):'未连接'} | <b>AP</b> ${s.wifi.ap_mode?'开启':'关闭'}<br>`+
      `<b>PSRAM</b> ${s.psram_free_kb}/${s.psram_total_kb} KB | <b>音量</b> ${s.audio.volume}% | <b>灯</b> ${s.led.mode}`;
    document.getElementById('sleepMode').value=s.wifi.sleep_mode?'1':'0';
    document.getElementById('txDbm').value=s.wifi.tx_dbm||20;
    document.getElementById('dimSec').value=s.oled.dim_sec??60;
    document.getElementById('sleepSec').value=s.oled.sleep_sec??180;
    const w=await (await fetch('/api/wifi?action=list')).json();
    const box=document.getElementById('savedList');
    if(!w.saved||!w.saved.length){box.innerHTML='<div class="meta">暂无保存记录</div>';return;}
    box.innerHTML=w.saved.map(x=>`<div class="row"><div><div class="ssid">${x.idx===0?'★ ':''}${x.ssid}</div></div>`+
      `<div>${x.idx>0?`<button class="sec" style="margin:0 4px 0 0;padding:4px 8px;font-size:12px" onclick="setDef(${x.idx})">首选</button>`:''}`+
      `<button class="del" onclick="delWifi(${x.idx})">删除</button></div></div>`).join('');
  }catch(e){document.getElementById('statBox').innerText='读取状态失败: '+e;}
}
async function scanWifi(){
  const box=document.getElementById('scanList'); box.innerHTML='<div class="meta">扫描中...</div>';
  const r=await (await fetch('/api/wifi?action=scan')).json();
  box.innerHTML=(r.networks||[]).map(n=>`<div class="row" style="cursor:pointer" onclick="pick('${n.ssid.replace(/'/g,"\\'")}')"><span class="ssid">${n.ssid}</span><span class="meta">${n.rssi} dBm ${n.enc?'🔒':''}</span></div>`).join('')||'<div class="meta">未扫描到信号</div>';
}
function pick(s){document.getElementById('ssid').value=s;document.getElementById('pass').focus();}
async function connectWifi(){
  const ssid=document.getElementById('ssid').value.trim(), pass=document.getElementById('pass').value;
  const m=document.getElementById('wifiMsg');
  if(!ssid){m.className='msg err';m.innerText='请输入 SSID';return;}
  m.className='msg'; m.innerText='正在连接，请稍候...';
  const r=await (await fetch(`/api/wifi?action=connect&ssid=${encodeURIComponent(ssid)}&pass=${encodeURIComponent(pass)}`)).json();
  m.className=r.ok?'msg':'msg err';
  m.innerText=r.ok?`已连接 ${r.ip}，正在刷新状态...`:('连接失败: '+(r.error||'超时'));
  setTimeout(refresh,1500);
}
async function delWifi(i){await fetch('/api/wifi?action=delete&idx='+i);refresh();}
async function setDef(i){await fetch('/api/wifi?action=default&idx='+i);refresh();}
async function saveAdv(){
  const sl=document.getElementById('sleepMode').value, tx=document.getElementById('txDbm').value;
  const d=document.getElementById('dimSec').value, slp=document.getElementById('sleepSec').value;
  await fetch(`/api/wifi?action=power&sleep=${sl}&tx_dbm=${tx}`);
  await fetch(`/api/oled?dim_sec=${d}&sleep_sec=${slp}`);
  document.getElementById('advMsg').innerText='高级设置已保存并立即生效';
  refresh();
}
function uploadOta(){
  const f=document.getElementById('otaFile').files[0], m=document.getElementById('otaMsg'), bar=document.getElementById('otaBar');
  if(!f){m.className='msg err';m.innerText='请先选择 .bin 固件文件';return;}
  const fd=new FormData(); fd.append('firmware',f);
  const xhr=new XMLHttpRequest(); xhr.open('POST','/api/ota',true);
  xhr.upload.onprogress=e=>{if(e.lengthComputable){const p=Math.round(e.loaded/e.total*100);bar.style.width=p+'%';m.innerText='上传刷写中 '+p+'%...';}};
  xhr.onload=()=>{try{const r=JSON.parse(xhr.responseText);m.className=r.ok?'msg':'msg err';m.innerText=r.ok?'刷写成功！设备即将重启...':('失败: '+r.error);}catch(e){m.innerText='完成: '+xhr.responseText;}};
  xhr.onerror=()=>{m.className='msg err';m.innerText='上传中断';};
  xhr.send(fd);
}
async function rebootDev(){await fetch('/api/reboot');alert('设备正在重启');}
refresh();
</script>
</body>
</html>)HTML";
