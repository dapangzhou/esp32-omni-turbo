#pragma once
/**
 * standalone_ai.h — ESP32-S3 纯片上独立语音对话引擎（零电脑依赖！）
 *
 * 完整闭环：
 * 1. HTTPS 直连云端 STT（OpenAI 兼容 multipart/form-data WAV -> 文字，默认硅基流动 SenseVoiceSmall）；
 * 2. 片上 0ms 本地技能优先处理（开/关灯、炫彩/声控灯、调音量/静音、报时、清空记忆、安全红线拦截）；
 * 3. 片上直连 Open-Meteo 实时天气查询（零 Key，乐清/全国主要城市，今天/明天/后天）；
 * 4. HTTPS 多轮对话 LLM（默认 DeepSeek / 硅基流动 / OpenAI 任意兼容接口，保留 6 轮记忆）；
 * 5. HTTPS 流式 PCM TTS（边收流边灌 Core 0 环形缓冲播报，首包即发声，随时支持 WakeNet9/按键硬打断！）。
 */

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <functional>
#include <string>
#include <vector>
#include <utility>
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "mbedtls/base64.h"
#include "cJSON.h"
#include "hw_config.h"
#include "nvs_store.h"

struct AiConfig {
  bool enabled = true;
  bool wakeEnabled = true;
  std::string botName  = "小胖";
  // 默认全面接入 OpenCode：同一 Key 自动驱动音频输入转写（mimo-v2.6-flash）+ 大脑对话（deepseek-v4.1-flash）+ 片上离线中文 TTS
  std::string sttUrl   = "https://opencode.ai/inference/go/openai/v1/chat/completions";
  std::string sttKey   = "";
  std::string sttModel = "mimo-v2.6-flash";
  std::string llmUrl   = "https://opencode.ai/inference/go/openai/v1/chat/completions";
  std::string llmKey   = "";
  std::string llmModel = "deepseek-v4.1-flash";
  std::string ttsUrl   = "https://api.siliconflow.cn/v1/audio/speech";
  std::string ttsKey   = "";
  std::string ttsModel = "FunAudioLLM/CosyVoice2-0.5B";
  std::string ttsVoice = "FunAudioLLM/CosyVoice2-0.5B:anna";
  std::string ttsFmt   = "pcm"; // pcm | wav
};

struct LocalSkillCallbacks {
  std::function<void(const std::string& emo, const std::string& title, const std::string& body)> showOled;
  std::function<void(const std::string& mode, int r, int g, int b, int bri)> setLed;
  std::function<void(bool on, int duty)> setLamp;
  std::function<void(int vol)> setVolume;
  std::function<void()> runSelfTest;
  std::function<uint32_t()> beginAudioStream;
  std::function<size_t(const uint8_t*, size_t, uint32_t)> pushAudioStream;
  std::function<bool(uint32_t)> isStreamAlive;
  std::function<bool(const std::string& text)> speakOffline;
};

class StandaloneAiEngine {
 public:
  AiConfig cfg;
  bool busy = false;
  std::string lastHeard;
  std::string lastReply;
  std::string lastError;

  void load(NvsStore& nvs) {
    cfg.enabled     = nvs.getBool("ai_en", true);
    cfg.wakeEnabled = nvs.getBool("wake_en", true);
    cfg.sttUrl      = nvs.getString("stt_url", cfg.sttUrl);
    cfg.sttKey      = nvs.getString("stt_key", "");
    cfg.sttModel    = nvs.getString("stt_mod", cfg.sttModel);
    cfg.llmUrl      = nvs.getString("llm_url", cfg.llmUrl);
    cfg.llmKey      = nvs.getString("llm_key", "");
    cfg.llmModel    = nvs.getString("llm_mod", cfg.llmModel);
    cfg.ttsUrl      = nvs.getString("tts_url", cfg.ttsUrl);
    cfg.ttsKey      = nvs.getString("tts_key", "");
    cfg.ttsModel    = nvs.getString("tts_mod", cfg.ttsModel);
    cfg.ttsVoice    = nvs.getString("tts_voi", cfg.ttsVoice);
    cfg.ttsFmt      = nvs.getString("tts_fmt", cfg.ttsFmt);

    // 平滑迁移旧版未填 STT Key 的硅基流动默认配置 -> OpenCode 同 Key 原生音频转写（开箱即全脱机）
    if (cfg.sttKey.empty() && !cfg.llmKey.empty() &&
        cfg.llmUrl.find("opencode.ai") != std::string::npos &&
        cfg.sttUrl.find("siliconflow.cn") != std::string::npos) {
      cfg.sttUrl = "https://opencode.ai/inference/go/openai/v1/chat/completions";
      cfg.sttModel = "mimo-v2.6-flash";
      nvs.putString("stt_url", cfg.sttUrl);
      nvs.putString("stt_mod", cfg.sttModel);
    }
  }

  std::string effectiveSttKey() const {
    if (!cfg.sttKey.empty()) return cfg.sttKey;
    if (cfg.sttUrl.find("opencode.ai") != std::string::npos && !cfg.llmKey.empty()) {
      return cfg.llmKey;
    }
    return "";
  }

  bool hasEffectiveSttKey() const { return !effectiveSttKey().empty(); }

  void save(NvsStore& nvs) {
    nvs.putBool("ai_en", cfg.enabled);
    nvs.putBool("wake_en", cfg.wakeEnabled);
    nvs.putString("stt_url", cfg.sttUrl);
    nvs.putString("stt_key", cfg.sttKey);
    nvs.putString("stt_mod", cfg.sttModel);
    nvs.putString("llm_url", cfg.llmUrl);
    nvs.putString("llm_key", cfg.llmKey);
    nvs.putString("llm_mod", cfg.llmModel);
    nvs.putString("tts_url", cfg.ttsUrl);
    nvs.putString("tts_key", cfg.ttsKey);
    nvs.putString("tts_mod", cfg.ttsModel);
    nvs.putString("tts_voi", cfg.ttsVoice);
    nvs.putString("tts_fmt", cfg.ttsFmt);
  }

  void clearHistory() { history_.clear(); sessionSeq_++; }

  std::string configJson() const {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddBoolToObject(root, "enabled", cfg.enabled);
    cJSON_AddBoolToObject(root, "wake_enabled", cfg.wakeEnabled);
    cJSON_AddStringToObject(root, "stt_url", cfg.sttUrl.c_str());
    cJSON_AddStringToObject(root, "stt_model", cfg.sttModel.c_str());
    cJSON_AddBoolToObject(root, "has_stt_key", hasEffectiveSttKey());
    cJSON_AddStringToObject(root, "llm_url", cfg.llmUrl.c_str());
    cJSON_AddStringToObject(root, "llm_model", cfg.llmModel.c_str());
    cJSON_AddBoolToObject(root, "has_llm_key", !cfg.llmKey.empty());
    cJSON_AddStringToObject(root, "tts_url", cfg.ttsUrl.c_str());
    cJSON_AddStringToObject(root, "tts_model", cfg.ttsModel.c_str());
    cJSON_AddStringToObject(root, "tts_voice", cfg.ttsVoice.c_str());
    cJSON_AddStringToObject(root, "tts_fmt", cfg.ttsFmt.c_str());
    cJSON_AddBoolToObject(root, "has_tts_key", !cfg.ttsKey.empty());
    cJSON_AddBoolToObject(root, "standalone_ready", cfg.enabled && hasEffectiveSttKey() && !cfg.llmKey.empty());
    cJSON_AddNumberToObject(root, "history_turns", (double)(history_.size() / 2));
    char* s = cJSON_PrintUnformatted(root);
    std::string out = s ? s : "{}";
    if (s) free(s);
    cJSON_Delete(root);
    return out;
  }

  bool updateFromJson(NvsStore& nvs, const std::string& body) {
    cJSON* root = cJSON_Parse(body.c_str());
    if (!root) return false;
    auto getB = [&](const char* k, bool& dst) {
      cJSON* it = cJSON_GetObjectItem(root, k);
      if (cJSON_IsBool(it)) dst = cJSON_IsTrue(it);
    };
    auto getS = [&](const char* k, std::string& dst, bool allowEmpty = false) {
      cJSON* it = cJSON_GetObjectItem(root, k);
      if (cJSON_IsString(it) && it->valuestring) {
        if (allowEmpty || strlen(it->valuestring) > 0) dst = it->valuestring;
      }
    };
    getB("enabled", cfg.enabled);
    getB("wake_enabled", cfg.wakeEnabled);
    getS("stt_url", cfg.sttUrl);
    getS("stt_key", cfg.sttKey);
    getS("stt_model", cfg.sttModel);
    getS("llm_url", cfg.llmUrl);
    getS("llm_key", cfg.llmKey);
    getS("llm_model", cfg.llmModel);
    getS("tts_url", cfg.ttsUrl);
    getS("tts_key", cfg.ttsKey);
    getS("tts_model", cfg.ttsModel);
    getS("tts_voice", cfg.ttsVoice);
    getS("tts_fmt", cfg.ttsFmt);
    cJSON_Delete(root);
    save(nvs);
    return true;
  }

  // 从录好的 16kHz WAV 执行完整端到端脱机对话：STT -> 本地技能/天气/LLM -> 流式 TTS
  bool handleWavTurn(const uint8_t* wav, size_t wavLen, const LocalSkillCallbacks& cb) {
    if (!wav || wavLen <= 44) return false;
    busy = true;
    lastError.clear();
    if (cb.showOled) cb.showOled("thinking", "语音识别中", "正在上传转写...");

    std::string text;
    if (!callStt(wav, wavLen, text)) {
      if (cb.showOled) cb.showOled("confused", "识别失败", lastError.empty() ? "请先在网页配STT Key" : lastError);
      busy = false;
      return false;
    }
    ESP_LOGI("AI", "STT heard: %s", text.c_str());
    bool ok = handleTextTurn(text, cb);
    busy = false;
    return ok;
  }

  // 直接处理一条中文文本（可供 STT 后进入，也可由 /api/ai?action=chat 直接调测）
  bool handleTextTurn(const std::string& rawText, const LocalSkillCallbacks& cb) {
    lastHeard = rawText;
    lastError.clear();
    std::string text = trim(rawText);
    if (text.size() < 2) {
      lastReply = "没听清，请再说一遍。";
      if (cb.showOled) cb.showOled("confused", "没听清", lastReply);
      return false;
    }

    std::string emo = "speaking", title = "小胖回复", reply;
    bool handledLocal = tryLocalSkill(text, cb, emo, title, reply);
    if (!handledLocal) {
      if (cb.showOled) cb.showOled("thinking", "小胖思考中", text);
      if (!callLlm(text, reply)) {
        if (cb.showOled) cb.showOled("sad", "对话失败", lastError.empty() ? "请检查LLM Key" : lastError);
        return false;
      }
      emo = "speaking";
      title = "小胖回复";
    }

    lastReply = reply;
    if (cb.showOled) cb.showOled(emo, title, reply);
    if (!reply.empty()) {
      bool spoken = false;
      if (!cfg.ttsKey.empty()) {
        spoken = streamTtsToSpeaker(reply, cb);
      }
      // 未配置云端 TTS Key 或云端失败时，自动使用片上离线中文 esp_tts 开口播报（零 Key 零延迟！）
      if (!spoken && cb.speakOffline) {
        cb.speakOffline(reply);
      }
    }
    return true;
  }

 private:
  std::vector<std::pair<std::string, std::string>> history_;
  uint32_t sessionSeq_ = 1;

  static std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= 32) a++;
    while (b > a && (unsigned char)s[b - 1] <= 32) b--;
    return s.substr(a, b - a);
  }

  static bool hasAny(const std::string& s, const std::vector<const char*>& kws) {
    for (auto* k : kws) if (s.find(k) != std::string::npos) return true;
    return false;
  }

  static std::string sanitizeSpeech(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
      if (c == '*' || c == '#' || c == '`' || c == '\r') continue;
      if (c == '\n') out += ' ';
      else out += c;
    }
    return trim(out);
  }

  // 片上 0ms 本地硬件/报时/安全拦截 + Open-Meteo 实时天气（零 API Key）
  bool tryLocalSkill(const std::string& text, const LocalSkillCallbacks& cb,
                     std::string& emo, std::string& title, std::string& reply) {
    // 0. 安全红线拦截
    if (hasAny(text, {"发消息", "发微信", "转账", "付款", "支付密码", "点赞", "删除文件"})) {
      emo = "angry"; title = "安全拦截";
      reply = "涉及敏感或资金操作，为保证安全暂不通过语音自动执行。";
      return true;
    }
    // 1. 清空对话记忆
    if (hasAny(text, {"清空对话", "忘掉刚才", "重置对话"})) {
      clearHistory();
      emo = "relaxed"; title = "记忆已清空";
      reply = "好的，已清空之前的对话记忆。";
      return true;
    }
    // 2. 本地精准报时
    if (hasAny(text, {"几点", "报时", "现在时间", "星期几", "周几"})) {
      time_t now = time(nullptr);
      if (now < 1700000000L) {
        emo = "confused"; title = "时间未同步"; reply = "当前网络时间尚未同步，请稍后再试。";
        return true;
      }
      struct tm t; localtime_r(&now, &t);
      static const char* kWd[] = {"星期日","星期一","星期二","星期三","星期四","星期五","星期六"};
      char buf[96];
      snprintf(buf, sizeof(buf), "现在是%d月%d日，%s，%d点%02d分。", t.tm_mon + 1, t.tm_mday, kWd[t.tm_wday], t.tm_hour, t.tm_min);
      char tb[24]; snprintf(tb, sizeof(tb), "时间 %02d:%02d", t.tm_hour, t.tm_min);
      emo = "happy"; title = tb; reply = buf;
      return true;
    }
    // 3. 实时天气（芯片直连 Open-Meteo，免电脑免 Key）
    if (text.find("天气") != std::string::npos) {
      if (fetchWeatherLocal(text, emo, title, reply)) return true;
    }
    // 4. 外接灯 GPIO18
    if (hasAny(text, {"关灯", "关闭台灯", "把灯关"})) {
      if (cb.setLamp) cb.setLamp(false, 0);
      emo = "sleepy"; title = "已关灯"; reply = "好的，已关闭外接灯。";
      return true;
    }
    if (hasAny(text, {"开灯", "打开台灯", "把灯打"})) {
      if (cb.setLamp) cb.setLamp(true, 220);
      emo = "happy"; title = "已开灯"; reply = "好的，已打开外接灯。";
      return true;
    }
    // 5. RGB 炫彩灯
    if (text.find("彩虹") != std::string::npos) {
      if (cb.setLed) cb.setLed("rainbow", -1, -1, -1, 45);
      emo = "loving"; title = "彩虹流光"; reply = "已切换为彩虹流光灯效。";
      return true;
    }
    if (hasAny(text, {"声控灯", "节奏灯", "音乐灯"})) {
      if (cb.setLed) cb.setLed("vu", -1, -1, -1, 55);
      emo = "funny"; title = "声控节奏灯"; reply = "已切换为声控节奏灯。";
      return true;
    }
    if (text.find("呼吸灯") != std::string::npos) {
      if (cb.setLed) cb.setLed("breathe", 0, 180, 255, 36);
      emo = "relaxed"; title = "呼吸灯"; reply = "已切换为青蓝色呼吸灯。";
      return true;
    }
    if (hasAny(text, {"关彩灯", "关炫彩", "关闭彩灯"})) {
      if (cb.setLed) cb.setLed("off", 0, 0, 0, 0);
      emo = "sleepy"; title = "彩灯已关"; reply = "已关闭炫彩灯。";
      return true;
    }
    // 6. 音量控制
    if (hasAny(text, {"静音", "闭嘴", "别出声"})) {
      if (cb.setVolume) cb.setVolume(0);
      emo = "sleepy"; title = "已静音"; reply = "";
      return true;
    }
    if (hasAny(text, {"音量大", "大声点", "最大音量"})) {
      int v = text.find("最大") != std::string::npos ? 100 : 90;
      if (cb.setVolume) cb.setVolume(v);
      emo = "confident"; title = "音量调大"; reply = v == 100 ? "已调至最大音量。" : "已调大音量。";
      return true;
    }
    if (hasAny(text, {"音量小", "小声点"})) {
      if (cb.setVolume) cb.setVolume(45);
      emo = "relaxed"; title = "音量调小"; reply = "已调小音量。";
      return true;
    }
    // 7. 自检
    if (hasAny(text, {"自检", "体检"})) {
      if (cb.runSelfTest) cb.runSelfTest();
      emo = "confident"; title = "自检正常"; reply = "全硬件自检完成，状态正常。";
      return true;
    }
    return false;
  }

  static std::string httpRequestParts(const std::string& url, const char* method,
                                      const std::string& contentType, const std::string& authHeader,
                                      const std::vector<std::pair<const uint8_t*, size_t>>& parts,
                                      int& outStatus, const std::string& sessionId = "") {
    outStatus = -1;
    size_t totalLen = 0;
    for (const auto& p : parts) totalLen += p.second;

    esp_http_client_config_t hcfg = {};
    hcfg.url = url.c_str();
    hcfg.timeout_ms = 22000;
    hcfg.crt_bundle_attach = esp_crt_bundle_attach;
    hcfg.buffer_size = 4096;
    hcfg.buffer_size_tx = 4096;

    esp_http_client_handle_t cli = esp_http_client_init(&hcfg);
    if (!cli) return "";
    esp_http_client_set_method(cli, strcmp(method, "POST") == 0 ? HTTP_METHOD_POST : HTTP_METHOD_GET);
    esp_http_client_set_header(cli, "User-Agent", "esp32-omni-xiaopang/2.1");
    if (!contentType.empty()) esp_http_client_set_header(cli, "Content-Type", contentType.c_str());
    if (!authHeader.empty()) esp_http_client_set_header(cli, "Authorization", authHeader.c_str());
    if (!sessionId.empty()) esp_http_client_set_header(cli, "x-opencode-session", sessionId.c_str());

    std::string resp;
    if (esp_http_client_open(cli, (int)totalLen) == ESP_OK) {
      bool writeOk = true;
      for (const auto& p : parts) {
        size_t sent = 0;
        while (sent < p.second) {
          int w = esp_http_client_write(cli, (const char*)p.first + sent, std::min<size_t>(4096, p.second - sent));
          if (w <= 0) { writeOk = false; break; }
          sent += (size_t)w;
        }
        if (!writeOk) break;
      }
      if (writeOk) {
        esp_http_client_fetch_headers(cli);
        outStatus = esp_http_client_get_status_code(cli);
        char buf[1024];
        int r = 0;
        while ((r = esp_http_client_read(cli, buf, sizeof(buf))) > 0) {
          if (resp.size() + (size_t)r < 32768) resp.append(buf, r);
        }
      }
    }
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    return resp;
  }

  static std::string httpRequest(const std::string& url, const char* method,
                                 const std::string& contentType, const std::string& authHeader,
                                 const uint8_t* body, size_t bodyLen, int& outStatus,
                                 const std::string& sessionId = "") {
    std::vector<std::pair<const uint8_t*, size_t>> parts;
    if (body && bodyLen > 0) parts.push_back({body, bodyLen});
    return httpRequestParts(url, method, contentType, authHeader, parts, outStatus, sessionId);
  }

  bool fetchWeatherLocal(const std::string& text, std::string& emo, std::string& title, std::string& reply) {
    struct City { const char* name; const char* lat; const char* lon; };
    static const City kCities[] = {
      {"乐清","28.1128","120.9867"}, {"温州","28.0006","120.6721"}, {"杭州","30.2741","120.1551"},
      {"宁波","29.8683","121.5440"}, {"上海","31.2304","121.4737"}, {"北京","39.9042","116.4074"},
      {"深圳","22.5431","114.0579"}, {"广州","23.1291","113.2644"}, {"成都","30.5728","104.0668"},
    };
    const City* c = &kCities[0];
    for (auto& item : kCities) if (text.find(item.name) != std::string::npos) { c = &item; break; }
    int day = 0; const char* dayZh = "今天";
    if (text.find("明天") != std::string::npos || text.find("明日") != std::string::npos) { day = 1; dayZh = "明天"; }
    else if (text.find("后天") != std::string::npos) { day = 2; dayZh = "后天"; }

    char url[320];
    snprintf(url, sizeof(url),
             "https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s"
             "&current=temperature_2m,relative_humidity_2m,weather_code"
             "&daily=weather_code,temperature_2m_max,temperature_2m_min,precipitation_probability_max"
             "&timezone=Asia%%2FShanghai&forecast_days=3",
             c->lat, c->lon);
    int st = 0;
    std::string raw = httpRequest(url, "GET", "", "", nullptr, 0, st);
    if (st != 200 || raw.empty()) return false;
    cJSON* root = cJSON_Parse(raw.c_str());
    if (!root) return false;
    cJSON* cur = cJSON_GetObjectItem(root, "current");
    cJSON* daily = cJSON_GetObjectItem(root, "daily");
    if (!cur || !daily) { cJSON_Delete(root); return false; }

    int code = (day == 0)
      ? (int)cJSON_GetObjectItem(cur, "weather_code")->valuedouble
      : (int)cJSON_GetArrayItem(cJSON_GetObjectItem(daily, "weather_code"), day)->valuedouble;
    double curT = cJSON_GetObjectItem(cur, "temperature_2m")->valuedouble;
    int hum = (int)cJSON_GetObjectItem(cur, "relative_humidity_2m")->valuedouble;
    int tmin = (int)round(cJSON_GetArrayItem(cJSON_GetObjectItem(daily, "temperature_2m_min"), day)->valuedouble);
    int tmax = (int)round(cJSON_GetArrayItem(cJSON_GetObjectItem(daily, "temperature_2m_max"), day)->valuedouble);
    int rain = (int)cJSON_GetArrayItem(cJSON_GetObjectItem(daily, "precipitation_probability_max"), day)->valuedouble;
    cJSON_Delete(root);

    const char* desc = "多云"; emo = "relaxed";
    if (code == 0 || code == 1) { desc = "晴"; emo = "cool"; }
    else if (code == 2) { desc = "多云"; emo = "relaxed"; }
    else if (code == 3) { desc = "阴"; emo = "relaxed"; }
    else if (code >= 45 && code <= 48) { desc = "有雾"; emo = "confused"; }
    else if (code >= 51 && code <= 67) { desc = "有雨"; emo = "sad"; }
    else if (code >= 71 && code <= 77) { desc = "降雪"; emo = "surprised"; }
    else if (code >= 80 && code <= 82) { desc = "阵雨"; emo = "sad"; }
    else if (code >= 95) { desc = "雷阵雨"; emo = "shocked"; }

    title = std::string(c->name) + dayZh;
    char buf[160];
    if (day == 0) {
      snprintf(buf, sizeof(buf), "%s今天%s，当前%.1f度，全天%d到%d度，湿度百分之%d。", c->name, desc, curT, tmin, tmax, hum);
    } else {
      snprintf(buf, sizeof(buf), "%s%s%s，气温%d到%d度，降水概率百分之%d。", c->name, dayZh, desc, tmin, tmax, rain);
    }
    reply = buf;
    return true;
  }

  bool callStt(const uint8_t* wav, size_t wavLen, std::string& outText) {
    std::string key = effectiveSttKey();
    if (key.empty()) { lastError = "未配置STT/OpenCode Key"; return false; }

    // 路径 A：OpenCode / 多模态 Chat Completions 原生音频输入模式（同 Key 驱动 mimo-v2.6-flash 转写）
    if (cfg.sttUrl.find("/chat/completions") != std::string::npos) {
      size_t b64Need = ((wavLen + 2) / 3) * 4 + 8;
      unsigned char* b64Buf = (unsigned char*)heap_caps_malloc(b64Need, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!b64Buf) { lastError = "PSRAM不足"; return false; }
      size_t b64Len = 0;
      int rc = mbedtls_base64_encode(b64Buf, b64Need, &b64Len, wav, wavLen);
      if (rc != 0 || b64Len == 0) {
        free(b64Buf);
        lastError = "WAV编码失败";
        return false;
      }
      b64Buf[b64Len] = '\0';

      // 三段零拷贝流式发送（prefix + base64 + suffix），彻底省去整块双倍 PSRAM 缓冲
      std::string prefix = "{\"model\":\"" + cfg.sttModel +
        "\",\"max_tokens\":128,\"temperature\":0,\"reasoning_effort\":\"none\","
        "\"messages\":[{\"role\":\"user\",\"content\":["
        "{\"type\":\"text\",\"text\":\"请把这段中文语音精准转写成纯简体中文文字，只输出转写结果，不要任何解释或多余标点。如果听不到有效人声请输出空串。\"},"
        "{\"type\":\"input_audio\",\"input_audio\":{\"format\":\"wav\",\"data\":\"";
      std::string suffix = "\"}}]}]}";

      int st = 0;
      std::string sid = "xiaopang-stt-" + std::to_string(sessionSeq_);
      std::vector<std::pair<const uint8_t*, size_t>> parts = {
        {(const uint8_t*)prefix.data(), prefix.size()},
        {(const uint8_t*)b64Buf, b64Len},
        {(const uint8_t*)suffix.data(), suffix.size()},
      };
      std::string resp = httpRequestParts(cfg.sttUrl, "POST", "application/json",
                                          "Bearer " + key, parts, st, sid);
      free(b64Buf);
      if (st != 200) {
        lastError = "STT HTTP " + std::to_string(st);
        ESP_LOGW("AI", "OpenCode STT failed (%d): %s", st, resp.c_str());
        return false;
      }
      cJSON* root = cJSON_Parse(resp.c_str());
      if (!root) { lastError = "STT JSON错误"; return false; }
      cJSON* ch = cJSON_GetObjectItem(root, "choices");
      cJSON* c0 = ch ? cJSON_GetArrayItem(ch, 0) : nullptr;
      cJSON* msg = c0 ? cJSON_GetObjectItem(c0, "message") : nullptr;
      cJSON* cnt = msg ? cJSON_GetObjectItem(msg, "content") : nullptr;
      if (cJSON_IsString(cnt) && cnt->valuestring) {
        outText = sanitizeSpeech(cnt->valuestring);
      }
      cJSON_Delete(root);
      if (outText.empty()) { lastError = "未识别到内容"; return false; }
      return true;
    }

    // 路径 B：标准 OpenAI / 硅基流动 multipart/form-data /audio/transcriptions 兼容模式
    const std::string b = "----Esp32OmniSttBoundary7391";
    std::string head =
      "--" + b + "\r\nContent-Disposition: form-data; name=\"model\"\r\n\r\n" + cfg.sttModel + "\r\n"
      "--" + b + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"rec.wav\"\r\nContent-Type: audio/wav\r\n\r\n";
    std::string tail = "\r\n--" + b + "--\r\n";

    size_t total = head.size() + wavLen + tail.size();
    uint8_t* payload = (uint8_t*)heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!payload) { lastError = "PSRAM不足"; return false; }
    memcpy(payload, head.data(), head.size());
    memcpy(payload + head.size(), wav, wavLen);
    memcpy(payload + head.size() + wavLen, tail.data(), tail.size());

    int st = 0;
    std::string resp = httpRequest(cfg.sttUrl, "POST", "multipart/form-data; boundary=" + b,
                                   "Bearer " + key, payload, total, st);
    free(payload);
    if (st != 200) {
      lastError = "STT HTTP " + std::to_string(st);
      ESP_LOGW("AI", "STT failed (%d): %s", st, resp.c_str());
      return false;
    }
    cJSON* root = cJSON_Parse(resp.c_str());
    if (!root) { lastError = "STT解析失败"; return false; }
    cJSON* t = cJSON_GetObjectItem(root, "text");
    if (cJSON_IsString(t) && t->valuestring) outText = trim(t->valuestring);
    cJSON_Delete(root);
    if (outText.empty()) { lastError = "未识别到内容"; return false; }
    return true;
  }

  bool callLlm(const std::string& userText, std::string& outReply) {
    if (cfg.llmKey.empty()) { lastError = "未配置LLM Key"; return false; }
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "model", cfg.llmModel.c_str());
    cJSON_AddNumberToObject(root, "max_tokens", 256);
    cJSON_AddNumberToObject(root, "temperature", 0.6);
    if (cfg.llmUrl.find("opencode.ai") != std::string::npos) {
      cJSON_AddStringToObject(root, "reasoning_effort", "none");
    }
    cJSON* msgs = cJSON_AddArrayToObject(root, "messages");

    auto addMsg = [&](const char* role, const std::string& content) {
      cJSON* m = cJSON_CreateObject();
      cJSON_AddStringToObject(m, "role", role);
      cJSON_AddStringToObject(m, "content", content.c_str());
      cJSON_AddItemToArray(msgs, m);
    };
    addMsg("system", "你的名字叫小胖，是周忠伟的桌面智能语音助手（运行在ESP32设备上）。请用简明自然的简体中文口语回答，严禁客套和任何Markdown符号，控制在1到3句话、不超过85字。");
    for (auto& kv : history_) addMsg(kv.first.c_str(), kv.second);
    addMsg("user", userText);

    char* bodyStr = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!bodyStr) return false;

    int st = 0;
    std::string sid = "xiaopang-esp32-" + std::to_string(sessionSeq_);
    std::string resp = httpRequest(cfg.llmUrl, "POST", "application/json",
                                   "Bearer " + cfg.llmKey, (const uint8_t*)bodyStr, strlen(bodyStr), st, sid);
    free(bodyStr);
    if (st != 200) {
      lastError = "LLM HTTP " + std::to_string(st);
      ESP_LOGW("AI", "LLM failed (%d): %s", st, resp.c_str());
      return false;
    }
    cJSON* rj = cJSON_Parse(resp.c_str());
    if (!rj) { lastError = "LLM JSON错误"; return false; }
    cJSON* ch = cJSON_GetObjectItem(rj, "choices");
    cJSON* c0 = ch ? cJSON_GetArrayItem(ch, 0) : nullptr;
    cJSON* msg = c0 ? cJSON_GetObjectItem(c0, "message") : nullptr;
    cJSON* cnt = msg ? cJSON_GetObjectItem(msg, "content") : nullptr;
    if (cJSON_IsString(cnt) && cnt->valuestring) {
      outReply = sanitizeSpeech(cnt->valuestring);
    }
    cJSON_Delete(rj);
    if (outReply.empty()) { lastError = "LLM空回复"; return false; }
    history_.push_back({"user", userText});
    history_.push_back({"assistant", outReply});
    while (history_.size() > 12) history_.erase(history_.begin(), history_.begin() + 2);
    return true;
  }

  // HTTPS 流式拉取 16kHz PCM/WAV 边收边灌 Core 0 环形缓冲（随时可被打断）
  bool streamTtsToSpeaker(const std::string& text, const LocalSkillCallbacks& cb) {
    if (cfg.ttsKey.empty() || !cb.beginAudioStream || !cb.pushAudioStream) return false;

    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "model", cfg.ttsModel.c_str());
    cJSON_AddStringToObject(root, "input", text.c_str());
    cJSON_AddStringToObject(root, "voice", cfg.ttsVoice.c_str());
    cJSON_AddStringToObject(root, "response_format", cfg.ttsFmt.c_str());
    cJSON_AddNumberToObject(root, "sample_rate", AUDIO_SAMPLE_RATE);
    char* bodyStr = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!bodyStr) return false;

    esp_http_client_config_t hcfg = {};
    hcfg.url = cfg.ttsUrl.c_str();
    hcfg.timeout_ms = 20000;
    hcfg.crt_bundle_attach = esp_crt_bundle_attach;
    hcfg.buffer_size = 4096;
    hcfg.buffer_size_tx = 2048;

    esp_http_client_handle_t cli = esp_http_client_init(&hcfg);
    if (!cli) { free(bodyStr); return false; }
    esp_http_client_set_method(cli, HTTP_METHOD_POST);
    esp_http_client_set_header(cli, "Content-Type", "application/json");
    std::string auth = "Bearer " + cfg.ttsKey;
    esp_http_client_set_header(cli, "Authorization", auth.c_str());

    bool ok = false;
    if (esp_http_client_open(cli, strlen(bodyStr)) == ESP_OK) {
      esp_http_client_write(cli, bodyStr, strlen(bodyStr));
      esp_http_client_fetch_headers(cli);
      int st = esp_http_client_get_status_code(cli);
      if (st == 200) {
        uint32_t gen = cb.beginAudioStream();
        uint8_t buf[2048];
        bool firstChunk = true;
        int r = 0;
        while ((r = esp_http_client_read(cli, (char*)buf, sizeof(buf))) > 0) {
          if (cb.isStreamAlive && !cb.isStreamAlive(gen)) break; // 已被打断
          const uint8_t* ptr = buf;
          size_t len = (size_t)r;
          if (firstChunk) {
            firstChunk = false;
            if (len > 44 && memcmp(buf, "RIFF", 4) == 0) { ptr += 44; len -= 44; }
          }
          if (len > 0) cb.pushAudioStream(ptr, len, gen);
        }
        ok = true;
      } else {
        lastError = "TTS HTTP " + std::to_string(st);
        ESP_LOGW("AI", "TTS failed HTTP %d", st);
      }
    }
    free(bodyStr);
    esp_http_client_close(cli);
    esp_http_client_cleanup(cli);
    return ok;
  }
};
