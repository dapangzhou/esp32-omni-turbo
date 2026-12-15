#pragma once
/**
 * offline_tts.h — ESP32-S3 片上 100% 离线中文语音合成引擎（基于 esp_tts + voice_data 独立分区 mmap）
 *
 * 特点：
 * - 零 API Key、零云端费用、零网络依赖，关机带出门随时能开口播报 OpenCode 回复与本地技能；
 * - 2.8 MB 语音库独立放在 Flash `voice_data` 分区，通过 esp_partition_mmap 直接只读映射，不挤占内部 SRAM/PSRAM；
 * - 按标点分句流式合成 16kHz PCM 推送到 Core 0 环形播放队列，支持随时按键/唤醒词毫秒级硬打断；
 * - 自动兼容 16000Hz 与 8000Hz 语音库（8kHz 自动 2x 线性插值上采样至 16kHz）。
 */

#include <stdint.h>
#include <string.h>
#include <ctype.h>
#include <functional>
#include <string>
#include <vector>
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_tts.h"
#include "esp_tts_voice_template.h"
#include "hw_config.h"

class OfflineTtsEngine {
 public:
  bool ready = false;
  int voiceSampleRate = 16000;
  std::string voiceName;

  bool begin() {
    if (ready) return true;
    if (!mutex_) mutex_ = xSemaphoreCreateMutex();
    const esp_partition_t* part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "voice_data");
    if (!part) {
      ESP_LOGW("OTTS", "Partition 'voice_data' not found; offline Chinese TTS disabled.");
      return false;
    }
    const void* ptr = nullptr;
    esp_err_t err = esp_partition_mmap(part, 0, part->size, ESP_PARTITION_MMAP_DATA, &ptr, &mmapHandle_);
    if (err != ESP_OK || !ptr) {
      ESP_LOGW("OTTS", "esp_partition_mmap(voice_data) failed: %s", esp_err_to_name(err));
      return false;
    }
    voice_ = esp_tts_voice_set_init(&esp_tts_voice_template, (void*)ptr);
    if (!voice_) {
      ESP_LOGW("OTTS", "esp_tts_voice_set_init failed (check voice_data flashed?)");
      return false;
    }
    tts_ = esp_tts_create(voice_);
    if (!tts_) {
      ESP_LOGW("OTTS", "esp_tts_create failed");
      return false;
    }
    voiceSampleRate = (voice_->sample_rate > 0) ? voice_->sample_rate : 16000;
    voiceName = (voice_->voice_name && voice_->voice_name[0]) ? voice_->voice_name : "xiaole";
    ready = true;
    ESP_LOGI("OTTS", "Offline Chinese TTS READY! voice=%s sr=%dHz part_kb=%u",
             voiceName.c_str(), voiceSampleRate, (unsigned)(part->size / 1024));
    return true;
  }

  // 流式合成中文并推送到喇叭播放队列（speed: 0 最慢 ~ 5 最快，默认 3 明快自然）
  bool speak(const std::string& rawText,
             const std::function<uint32_t()>& beginStream,
             const std::function<size_t(const uint8_t*, size_t, uint32_t)>& pushStream,
             const std::function<bool(uint32_t)>& isAlive,
             unsigned int speed = 3) {
    if (!ready || !tts_ || rawText.empty() || !beginStream || !pushStream) return false;
    uint32_t gen = beginStream();
    return speakAppend(rawText, gen, pushStream, isAlive, speed);
  }

  // 增量追加合成（不清空已有环形缓冲，专供 SSE 流式 LLM 首句即开口、后续句无缝续播！）
  bool speakAppend(const std::string& rawText,
                   uint32_t gen,
                   const std::function<size_t(const uint8_t*, size_t, uint32_t)>& pushStream,
                   const std::function<bool(uint32_t)>& isAlive,
                   unsigned int speed = 3) {
    if (!ready || !tts_ || rawText.empty() || !pushStream) return false;
    if (isAlive && !isAlive(gen)) return false;
    if (mutex_ && xSemaphoreTake(mutex_, pdMS_TO_TICKS(5000)) != pdTRUE) return false;

    std::string clean = normalizeForChineseTts(rawText);
    if (clean.empty()) {
      if (mutex_) xSemaphoreGive(mutex_);
      return false;
    }

    std::vector<std::string> segs = splitChineseSentences(clean);
    bool pushedAny = false;

    for (const auto& seg : segs) {
      if (isAlive && !isAlive(gen)) break;
      if (seg.empty()) continue;

      esp_tts_stream_reset(tts_);
      if (!esp_tts_parse_chinese(tts_, seg.c_str())) continue;

      int len = 0;
      int16_t prevSample = 0;
      while (true) {
        if (isAlive && !isAlive(gen)) break;
        short* pcm = esp_tts_stream_play(tts_, &len, speed);
        if (!pcm || len <= 0) break;

        if (voiceSampleRate == AUDIO_SAMPLE_RATE) {
          size_t bytes = (size_t)len * sizeof(int16_t);
          if (pushStream((const uint8_t*)pcm, bytes, gen) > 0) pushedAny = true;
        } else if (voiceSampleRate == 8000 && AUDIO_SAMPLE_RATE == 16000) {
          // 8kHz -> 16kHz 线性插值 2x 上采样（复用 upBuf_ 零反复分配）
          upBuf_.resize((size_t)len * 2);
          for (int i = 0; i < len; i++) {
            int16_t cur = pcm[i];
            upBuf_[i * 2]     = (int16_t)(((int32_t)prevSample + (int32_t)cur) / 2);
            upBuf_[i * 2 + 1] = cur;
            prevSample = cur;
          }
          size_t bytes = upBuf_.size() * sizeof(int16_t);
          if (pushStream((const uint8_t*)upBuf_.data(), bytes, gen) > 0) pushedAny = true;
        } else {
          size_t bytes = (size_t)len * sizeof(int16_t);
          if (pushStream((const uint8_t*)pcm, bytes, gen) > 0) pushedAny = true;
        }
      }
      // 句间加入 60ms 紧凑柔和停顿
      if (!isAlive || isAlive(gen)) {
        static const int16_t kPause[960] = {0}; // 60ms
        pushStream((const uint8_t*)kPause, sizeof(kPause), gen);
      }
    }

    esp_tts_stream_reset(tts_);
    if (mutex_) xSemaphoreGive(mutex_);
    return pushedAny;
  }

 private:
  esp_partition_mmap_handle_t mmapHandle_ = 0;
  esp_tts_voice_t* voice_ = nullptr;
  esp_tts_handle_t tts_ = nullptr;
  SemaphoreHandle_t mutex_ = nullptr;
  std::vector<int16_t> upBuf_;

  // 将小数点、负号、百分比与常见英文词转换为纯中文友好文本，显著提升 esp_tts 朗读自然度
  static std::string normalizeForChineseTts(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 32);
    for (size_t i = 0; i < in.size(); i++) {
      unsigned char c = (unsigned char)in[i];
      if (c == '.' && i > 0 && i + 1 < in.size() && isdigit((unsigned char)in[i - 1]) && isdigit((unsigned char)in[i + 1])) {
        out += "点";
      } else if (c == '-' && i + 1 < in.size() && isdigit((unsigned char)in[i + 1])) {
        if (i == 0 || !isdigit((unsigned char)in[i - 1])) out += "零下";
        else out += "到";
      } else if (c == '%') {
        out += "百分之";
      } else if (c == '*' || c == '#' || c == '`' || c == '_' || c == '\r' || c == '\n' || c == '\t') {
        out += ' ';
      } else if (c == ':' || c == ';') {
        out += "，";
      } else if (c == '(' || c == ')' || c == '[' || c == ']') {
        out += ' ';
      } else {
        out.push_back((char)c);
      }
    }
    return out;
  }

  static std::vector<std::string> splitChineseSentences(const std::string& s) {
    std::vector<std::string> res;
    std::string cur;
    size_t i = 0;
    while (i < s.size()) {
      unsigned char c = (unsigned char)s[i];
      size_t step = 1;
      if ((c & 0xE0) == 0xC0) step = 2;
      else if ((c & 0xF0) == 0xE0) step = 3;
      else if ((c & 0xF8) == 0xF0) step = 4;
      if (i + step > s.size()) step = s.size() - i;

      std::string ch = s.substr(i, step);
      i += step;

      bool isBreak = (ch == "。" || ch == "！" || ch == "？" || ch == "；" || ch == "!" || ch == "?" ||
                      (cur.size() >= 48 && (ch == "，" || ch == ",")));
      if (isBreak) {
        if (!cur.empty()) { res.push_back(cur); cur.clear(); }
      } else {
        cur += ch;
        if (cur.size() >= 84) { res.push_back(cur); cur.clear(); }
      }
    }
    if (!cur.empty()) res.push_back(cur);
    return res;
  }
};
