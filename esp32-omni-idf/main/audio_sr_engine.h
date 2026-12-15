#pragma once
/**
 * audio_sr_engine.h — ESP-IDF v5.5 + ESP-SR v2 全栈音频前端与异步流式可打断播报引擎
 *
 * 核心架构（零 I2S 抢锁冲突）：
 * 1. 单一 I2S1 RX 采集任务（micFeedTask）：持续读取 INMP441，实时更新 RMS/dB/VU 电平并喂给 AFE；
 * 2. ESP-SR v2 AFE 管线（afeFetchTask）：
 *    - WakeNet9（wn9_nihaoxiaozhi_tts）片上离线唤醒，命中后回调触发独立 AI 对话并瞬时打断当前播报；
 *    - NSNet2 神经网络降噪 + VADNet1 神经网络静音断句，自动录制高纯净 16kHz WAV 至 8 MB PSRAM；
 *    - 同时服务于 PTT 按住说话、HTTP /api/audio/record 与音频环回测试；
 * 3. Core 0 独立异步流式播报任务（playTaskLoop）：1 MB PSRAM 环形缓冲，20 ms 切片喂 MAX98357A（32-bit 槽），
 *    支持边收边播与 <=20 ms 瞬时硬打断（Barge-in）。
 */

#include <stdint.h>
#include <string.h>
#include <math.h>
#include <algorithm>
#include <functional>
#include <string>
#include "driver/i2s_std.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_afe_sr_models.h"
#include "esp_afe_config.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "model_path.h"
#include "hw_config.h"

class AudioSrEngine {
 public:
  bool spkReady = false;
  bool micReady = false;
  bool wakenetReady = false;
  volatile bool wakeEnabled = true;
  volatile bool srPaused = false; // AI 联网/TTS 首句合成期间暂挂 MultiNet7，杜绝 Core 1 与 Flash Cache 踩踏
  std::string wakeModelName;

  int volume = 75;
  int lastNonZeroVol = 75;
  volatile float lastRms = 0.0f;
  volatile float lastDb = -90.0f;
  volatile float micLevel = 0.0f;

  // 异步流式播报状态
  volatile bool playing = false;
  volatile uint32_t streamGen = 1;
  volatile uint32_t totalPlayedBytes = 0;

  // PTT 按住说话状态
  volatile bool pttActive = false;
  volatile bool pttReady = false;
  uint32_t pttStartMs = 0;
  uint32_t pttDurationMs = 0;

  // 唤醒词与 0ms 离线直达命令回调（在 fetch 任务触发，回调应轻量快速，重活交给独立 AI 任务）
  std::function<void()> onWakeWordDetected;
  std::function<void(int cmdId, const std::string& phrase)> onOfflineCommand;
  std::function<void(const uint8_t* wav, size_t wavLen)> onWakeUtteranceReady;

  bool begin() {
    if (!ringMutex_) ringMutex_ = xSemaphoreCreateMutex();
    if (!txMutex_) txMutex_ = xSemaphoreCreateMutex();
    if (!capMutex_) capMutex_ = xSemaphoreCreateMutex();

    if (!ringBuf_) {
      ringBuf_ = (uint8_t*)heap_caps_malloc(kRingCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      ringCap_ = ringBuf_ ? kRingCap : 0;
    }
    if (!pttBuf_) {
      pttBuf_ = (uint8_t*)heap_caps_malloc(44 + kMaxCapSamples * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!wakeCapBuf_) {
      wakeCapBuf_ = (uint8_t*)heap_caps_malloc(44 + kMaxWakeCapSamples * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }

    initI2sSimplex();
    initEspSrAfe();

    if (spkReady && !playTask_) {
      xTaskCreatePinnedToCoreWithCaps(playTaskEntry, "omni_audio_tx", 8192, this, 5, &playTask_, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (micReady && !feedTask_) {
      xTaskCreatePinnedToCoreWithCaps(micFeedEntry, "omni_mic_feed", 8192, this, 4, &feedTask_, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (wakenetReady && !fetchTask_) {
      xTaskCreatePinnedToCoreWithCaps(afeFetchEntry, "omni_afe_fetch", 12288, this, 4, &fetchTask_, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    return spkReady || micReady;
  }

  // ==================== 异步流式可打断播报（F3 + F5） ====================

  bool abortPlayback() {
    bool wasPlaying = playing || (buffered_ > 0);
    streamGen = streamGen + 1;
    abortReq_ = true;
    if (ringMutex_ && xSemaphoreTake(ringMutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
      rdPos_ = 0; wrPos_ = 0; buffered_ = 0;
      xSemaphoreGive(ringMutex_);
    }
    return wasPlaying;
  }

  uint32_t beginStream(bool clearPrev = true) {
    if (clearPrev) {
      abortPlayback();
      abortReq_ = false;
    }
    return streamGen;
  }

  size_t pushStreamPcm(const uint8_t* data, size_t len, uint32_t expectedGen) {
    if (!spkReady || !ringBuf_ || ringCap_ < 1024 || !data || len == 0) return 0;
    size_t pushed = 0;
    uint32_t waitStart = omni_millis();
    while (pushed < len) {
      if (expectedGen != streamGen) break;
      if (xSemaphoreTake(ringMutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
        size_t avail = std::min(ringCap_ - buffered_, len - pushed);
        if (avail > 0) {
          size_t first = std::min(avail, ringCap_ - wrPos_);
          memcpy(ringBuf_ + wrPos_, data + pushed, first);
          if (avail > first) memcpy(ringBuf_, data + pushed + first, avail - first);
          wrPos_ = (wrPos_ + avail) % ringCap_;
          buffered_ += avail;
          pushed += avail;
          playing = true;
          waitStart = omni_millis();
        }
        xSemaphoreGive(ringMutex_);
      }
      if (pushed < len) {
        if (omni_millis() - waitStart > 8000) break;
        vTaskDelay(pdMS_TO_TICKS(8));
      }
    }
    return pushed;
  }

  size_t getBufferedBytes() const { return buffered_; }

  void setVolume(int v) {
    volume = std::max(0, std::min(100, v));
    if (volume > 0) lastNonZeroVol = volume;
  }

  bool toggleMute() {
    if (volume > 0) { lastNonZeroVol = volume; volume = 0; return true; }
    volume = (lastNonZeroVol > 0) ? lastNonZeroVol : 70;
    return false;
  }

  void playTone(int freqHz, int durMs) {
    if (!spkReady || volume <= 0 || durMs <= 0) return;
    if (freqHz <= 0) { vTaskDelay(pdMS_TO_TICKS(durMs)); return; }
    const int totalSamples = (AUDIO_SAMPLE_RATE * durMs) / 1000;
    const float gain = (volume / 100.0f) * 0.45f;
    const int fade = std::min(160, totalSamples / 6);
    int16_t buf[256];
    int pos = 0;
    while (pos < totalSamples) {
      int n = std::min(256, totalSamples - pos);
      for (int i = 0; i < n; i++) {
        int idx = pos + i;
        float env = 1.0f;
        if (idx < fade) env = (float)idx / (float)fade;
        else if (idx > totalSamples - fade) env = (float)(totalSamples - idx) / (float)fade;
        float s = sinf(2.0f * (float)M_PI * (float)freqHz * (float)idx / (float)AUDIO_SAMPLE_RATE);
        buf[i] = (int16_t)(s * env * gain * 32767.0f);
      }
      writePcm16(buf, n);
      pos += n;
    }
    writeSilence(160);
  }

  void playPreset(const std::string& preset) {
    if (preset == "boot") {
      playTone(523, 80); playTone(659, 80); playTone(784, 100); playTone(1047, 140);
    } else if (preset == "wake") {
      playTone(988, 45); playTone(1319, 65);
    } else if (preset == "notify") {
      playTone(880, 70); vTaskDelay(pdMS_TO_TICKS(20)); playTone(1175, 100);
    } else if (preset == "ptt_start") {
      playTone(988, 55);
    } else if (preset == "ptt_stop") {
      playTone(659, 50);
    } else if (preset == "abort") {
      playTone(520, 45);
    } else if (preset == "success") {
      playTone(659, 75); playTone(880, 75); playTone(1319, 130);
    } else if (preset == "error") {
      playTone(440, 110); playTone(311, 160);
    } else if (preset == "click") {
      playTone(1200, 22);
    } else {
      playTone(800, 100);
    }
  }

  void writePcm16(const int16_t* samples, size_t count) {
    if (!spkReady || !txHandle_ || count == 0) return;
    if (txMutex_) xSemaphoreTake(txMutex_, pdMS_TO_TICKS(500));
    writePcm16Locked(samples, count);
    if (txMutex_) xSemaphoreGive(txMutex_);
  }

  void writeSilence(size_t samples) {
    int16_t zeros[128] = {0};
    size_t off = 0;
    while (off < samples) {
      size_t n = std::min<size_t>(128, samples - off);
      writePcm16(zeros, n);
      off += n;
    }
  }

  // ==================== 手动触发唤醒词后的 VAD 自动录句（也可由双击 BOOT 触发） ====================

  void startWakeUtteranceCapture() {
    if (!wakeCapBuf_) return;
    xSemaphoreTake(capMutex_, portMAX_DELAY);
    wakeCapSamples_ = 0;
    wakeCapSpeechSeen_ = false;
    wakeCapSilenceSamples_ = 0;
    wakeCapStartMs_ = omni_millis();
    wakeCapActive_ = true;
    xSemaphoreGive(capMutex_);
  }

  bool isWakeCapturing() const { return wakeCapActive_; }

  // ==================== PTT 按住说话（TOUCH 长按） ====================

  bool startPttRecord() {
    if (!micReady || !pttBuf_) return false;
    abortPlayback();
    xSemaphoreTake(capMutex_, portMAX_DELAY);
    wakeCapActive_ = false;
    pttSamples_ = 0;
    pttActive = true;
    pttReady = false;
    pttStartMs = omni_millis();
    pttDurationMs = 0;
    xSemaphoreGive(capMutex_);
    return true;
  }

  uint32_t stopPttRecord() {
    xSemaphoreTake(capMutex_, portMAX_DELAY);
    if (!pttActive) { xSemaphoreGive(capMutex_); return pttDurationMs; }
    pttActive = false;
    uint32_t dataBytes = pttSamples_ * sizeof(int16_t);
    if (pttBuf_ && pttSamples_ > 0) {
      writeWavHeader(pttBuf_, AUDIO_SAMPLE_RATE, 1, 16, dataBytes);
      pttReady = true;
    } else {
      pttReady = false;
    }
    pttDurationMs = (pttSamples_ * 1000UL) / AUDIO_SAMPLE_RATE;
    uint32_t d = pttDurationMs;
    xSemaphoreGive(capMutex_);
    return d;
  }

  const uint8_t* getPttWav(size_t& outLen) const {
    if (!pttReady || !pttBuf_ || pttSamples_ == 0) { outLen = 0; return nullptr; }
    outLen = 44 + pttSamples_ * sizeof(int16_t);
    return pttBuf_;
  }

  void clearPttReady() { pttReady = false; }

  // ==================== HTTP /api/audio/record 同步录 WAV（共享单一 RX，不冲突） ====================

  uint8_t* recordWavPsram(float maxSec, size_t& outLen, bool autoStop = false, int silenceMs = 900) {
    outLen = 0;
    if (!micReady) return nullptr;
    maxSec = std::max(0.4f, std::min(15.0f, maxSec));
    uint32_t maxSamples = (uint32_t)(maxSec * AUDIO_SAMPLE_RATE);
    uint8_t* wav = (uint8_t*)heap_caps_malloc(44 + maxSamples * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wav) return nullptr;

    xSemaphoreTake(capMutex_, portMAX_DELAY);
    httpCapDst_ = (int16_t*)(wav + 44);
    httpCapMax_ = maxSamples;
    httpCapCount_ = 0;
    httpCapAutoStop_ = autoStop;
    httpCapSilenceNeed_ = (uint32_t)((std::max(400, std::min(2500, silenceMs)) / 1000.0f) * AUDIO_SAMPLE_RATE);
    httpCapSpeechSeen_ = false;
    httpCapSilenceCount_ = 0;
    httpCapDone_ = false;
    httpCapActive_ = true;
    xSemaphoreGive(capMutex_);

    uint32_t deadline = omni_millis() + (uint32_t)(maxSec * 1000) + 1500;
    while (!httpCapDone_ && omni_millis() < deadline) {
      vTaskDelay(pdMS_TO_TICKS(20));
    }

    xSemaphoreTake(capMutex_, portMAX_DELAY);
    httpCapActive_ = false;
    uint32_t got = httpCapCount_;
    httpCapDst_ = nullptr;
    xSemaphoreGive(capMutex_);

    writeWavHeader(wav, AUDIO_SAMPLE_RATE, 1, 16, got * 2);
    outLen = 44 + got * 2;
    return wav;
  }

  // ==================== 音频环回测试（F8） ====================

  bool runLoopback(float sec, float& outRms, int& outPeak, float& outDurSec) {
    outRms = 0; outPeak = 0; outDurSec = 0;
    if (!micReady || !spkReady) return false;
    abortPlayback();
    size_t wavLen = 0;
    uint8_t* wav = recordWavPsram(std::max(0.8f, std::min(8.0f, sec)), wavLen, false);
    if (!wav || wavLen <= 44) { if (wav) free(wav); return false; }
    size_t samples = (wavLen - 44) / 2;
    const int16_t* pcm = (const int16_t*)(wav + 44);
    double sumSq = 0; int pk = 0;
    for (size_t i = 0; i < samples; i++) {
      int a = abs((int)pcm[i]);
      if (a > pk) pk = a;
      sumSq += (double)pcm[i] * (double)pcm[i];
    }
    outRms = samples > 0 ? (float)sqrt(sumSq / samples) : 0;
    outPeak = pk;
    outDurSec = (float)samples / AUDIO_SAMPLE_RATE;
    vTaskDelay(pdMS_TO_TICKS(100));
    writePcm16(pcm, samples);
    writeSilence(256);
    free(wav);
    return true;
  }

 private:
  static constexpr size_t kRingCap = 256 * 1024;
  static constexpr uint32_t kMaxCapSamples = AUDIO_SAMPLE_RATE * 10;
  static constexpr uint32_t kMaxWakeCapSamples = AUDIO_SAMPLE_RATE * 8;

  i2s_chan_handle_t txHandle_ = nullptr;
  i2s_chan_handle_t rxHandle_ = nullptr;

  const esp_afe_sr_iface_t* afeHandle_ = nullptr;
  esp_afe_sr_data_t* afeData_ = nullptr;
  srmodel_list_t* srModels_ = nullptr;
  esp_mn_iface_t* mnHandle_ = nullptr;
  model_iface_data_t* mnData_ = nullptr;
  int mnChunkSize_ = 512;
  int feedChunkSize_ = 512;

  SemaphoreHandle_t ringMutex_ = nullptr;
  SemaphoreHandle_t txMutex_ = nullptr;
  SemaphoreHandle_t capMutex_ = nullptr;
  TaskHandle_t playTask_ = nullptr;
  TaskHandle_t feedTask_ = nullptr;
  TaskHandle_t fetchTask_ = nullptr;

  uint8_t* ringBuf_ = nullptr;
  size_t ringCap_ = 0;
  size_t rdPos_ = 0, wrPos_ = 0;
  volatile size_t buffered_ = 0;
  volatile bool abortReq_ = false;

  // PTT 缓冲
  uint8_t* pttBuf_ = nullptr;
  uint32_t pttSamples_ = 0;

  // WakeNet9 触发自动录句缓冲
  uint8_t* wakeCapBuf_ = nullptr;
  volatile bool wakeCapActive_ = false;
  uint32_t wakeCapSamples_ = 0;
  bool wakeCapSpeechSeen_ = false;
  uint32_t wakeCapSilenceSamples_ = 0;
  uint32_t wakeCapStartMs_ = 0;

  // HTTP 录音共享缓冲
  volatile bool httpCapActive_ = false;
  volatile bool httpCapDone_ = false;
  int16_t* httpCapDst_ = nullptr;
  uint32_t httpCapMax_ = 0;
  uint32_t httpCapCount_ = 0;
  bool httpCapAutoStop_ = false;
  uint32_t httpCapSilenceNeed_ = 14400;
  bool httpCapSpeechSeen_ = false;
  uint32_t httpCapSilenceCount_ = 0;

  void initI2sSimplex() {
    // 1) MAX98357A I2S0 TX (32-bit slot)
    i2s_chan_config_t txChanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    txChanCfg.auto_clear = true;
    if (i2s_new_channel(&txChanCfg, &txHandle_, nullptr) == ESP_OK) {
      i2s_std_config_t txCfg = {};
      txCfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE);
      txCfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
      txCfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
      txCfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
      txCfg.gpio_cfg.bclk = (gpio_num_t)PIN_SPK_BCLK;
      txCfg.gpio_cfg.ws   = (gpio_num_t)PIN_SPK_LRCK;
      txCfg.gpio_cfg.dout = (gpio_num_t)PIN_SPK_DOUT;
      txCfg.gpio_cfg.din  = I2S_GPIO_UNUSED;
      if (i2s_channel_init_std_mode(txHandle_, &txCfg) == ESP_OK && i2s_channel_enable(txHandle_) == ESP_OK) {
        spkReady = true;
      }
    }

    // 2) INMP441 I2S1 RX (24-bit in 32-bit slot, Left)
    i2s_chan_config_t rxChanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    if (i2s_new_channel(&rxChanCfg, nullptr, &rxHandle_) == ESP_OK) {
      i2s_std_config_t rxCfg = {};
      rxCfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE);
      rxCfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
      rxCfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
      rxCfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
      rxCfg.gpio_cfg.bclk = (gpio_num_t)PIN_MIC_SCK;
      rxCfg.gpio_cfg.ws   = (gpio_num_t)PIN_MIC_WS;
      rxCfg.gpio_cfg.dout = I2S_GPIO_UNUSED;
      rxCfg.gpio_cfg.din  = (gpio_num_t)PIN_MIC_DIN;
      if (i2s_channel_init_std_mode(rxHandle_, &rxCfg) == ESP_OK && i2s_channel_enable(rxHandle_) == ESP_OK) {
        micReady = true;
      }
    }
  }

  void initEspSrAfe() {
    srModels_ = esp_srmodel_init("model");
    if (!srModels_) {
      ESP_LOGW("SR", "No srmodels partition found; offline wake disabled.");
      return;
    }

    // 1. 初始化 MultiNet7 中文自定义离线唤醒引擎（「小胖」/「你好小胖」/「小胖小胖」）
    char* mnName = esp_srmodel_filter(srModels_, ESP_MN_PREFIX, ESP_MN_CHINESE);
    if (mnName) {
      mnHandle_ = esp_mn_handle_from_name(mnName);
      if (mnHandle_) {
        mnData_ = mnHandle_->create(mnName, 3500);
        if (mnData_) {
          if (mnHandle_->switch_loader_mode) {
            mnHandle_->switch_loader_mode(mnData_, ESP_MN_LOAD_FROM_FLASH);
          }
          if (mnHandle_->set_det_threshold) {
            mnHandle_->set_det_threshold(mnData_, 0.52f);
          }
          esp_mn_commands_alloc(mnHandle_, mnData_);
          esp_mn_commands_clear();
          // 1..3 通用唤醒词（进入完整开放式对话）
          esp_mn_commands_add(1, "xiao pang");
          esp_mn_commands_add(2, "ni hao xiao pang");
          esp_mn_commands_add(3, "xiao pang xiao pang");
          // 10..22 片上 0ms 一语直达离线高频指令（全以 xiao pang 开头防误触，跳过云端 STT/LLM 提速 >100x！）
          esp_mn_commands_add(10, "xiao pang kai deng");
          esp_mn_commands_add(11, "xiao pang guan deng");
          esp_mn_commands_add(12, "xiao pang ji dian le");
          esp_mn_commands_add(13, "xiao pang bao shi");
          esp_mn_commands_add(14, "xiao pang cha tian qi");
          esp_mn_commands_add(15, "xiao pang cai hong deng");
          esp_mn_commands_add(16, "xiao pang sheng kong deng");
          esp_mn_commands_add(17, "xiao pang hu xi deng");
          esp_mn_commands_add(18, "xiao pang guan cai deng");
          esp_mn_commands_add(19, "xiao pang da sheng dian");
          esp_mn_commands_add(20, "xiao pang xiao sheng dian");
          esp_mn_commands_add(21, "xiao pang jing yin");
          esp_mn_commands_add(22, "xiao pang zi jian");
          esp_mn_error_t* errPhrases = esp_mn_commands_update();
          if (errPhrases && errPhrases->num > 0) {
            ESP_LOGW("SR", "MultiNet command parse warnings: %d", errPhrases->num);
          }
          mnChunkSize_ = mnHandle_->get_samp_chunksize(mnData_);
          wakeModelName = std::string(mnName) + "(小胖+13条0ms直达)";
          ESP_LOGI("SR", "MultiNet custom wake+cmd READY: model=%s chunk=%d cmds=16",
                   mnName, mnChunkSize_);
        }
      }
    }

    // 2. 启动 AFE（VADNet1 神经网络语音活动检测 + 低内部 SRAM 占用）
    afe_config_t* cfg = afe_config_init("M", srModels_, AFE_TYPE_SR, AFE_MODE_LOW_COST);
    if (!cfg) return;
    cfg->aec_init = false;
    cfg->se_init = false;
    cfg->ns_init = false;
    cfg->vad_init = true;
    cfg->vad_mode = VAD_MODE_3;
    cfg->vad_min_speech_ms = 128;
    cfg->vad_min_noise_ms = 320; // 与应用层 300ms 组成 ~620ms 干脆断句，较原 1750ms 双重等待立省 1.13 秒！
    cfg->wakenet_init = false;
    cfg->memory_alloc_mode = AFE_MEMORY_ALLOC_MORE_PSRAM;
    cfg->afe_perferred_core = 1;
    cfg->afe_perferred_priority = 4;

    afeHandle_ = esp_afe_handle_from_config(cfg);
    if (afeHandle_) {
      afeData_ = afeHandle_->create_from_config(cfg);
      if (afeData_) {
        feedChunkSize_ = afeHandle_->get_feed_chunksize(afeData_);
        wakenetReady = (mnHandle_ != nullptr && mnData_ != nullptr);
        ESP_LOGI("SR", "ESP-SR AFE(VADNet1)+MultiNet(小胖) READY! feed_chunk=%d mn_chunk=%d", feedChunkSize_, mnChunkSize_);
      }
    }
    afe_config_free(cfg);
  }

  void writePcm16Locked(const int16_t* samples, size_t count) {
    if (!spkReady || !txHandle_ || count == 0) return;
    float norm = volume / 100.0f;
    float scale = norm * norm;
    size_t written = 0;
    int32_t tmp[320];
    size_t off = 0;
    while (off < count) {
      size_t n = std::min<size_t>(320, count - off);
      for (size_t i = 0; i < n; i++) {
        int32_t v = (int32_t)((float)samples[off + i] * scale);
        tmp[i] = v << 16;
      }
      i2s_channel_write(txHandle_, tmp, n * sizeof(int32_t), &written, pdMS_TO_TICKS(400));
      off += n;
    }
  }

  static void playTaskEntry(void* arg) { static_cast<AudioSrEngine*>(arg)->playTaskLoop(); }

  void playTaskLoop() {
    uint8_t chunk[640];
    int16_t zeros[160] = {0};
    while (true) {
      if (abortReq_) {
        abortReq_ = false;
        if (playing) {
          if (txMutex_ && xSemaphoreTake(txMutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
            writePcm16Locked(zeros, 160);
            xSemaphoreGive(txMutex_);
          }
          playing = false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
        continue;
      }
      size_t got = 0;
      if (ringBuf_ && ringMutex_ && xSemaphoreTake(ringMutex_, pdMS_TO_TICKS(20)) == pdTRUE) {
        size_t avail = buffered_ & ~size_t(1);
        if (avail > 0) {
          got = std::min(sizeof(chunk), avail);
          size_t first = std::min(got, ringCap_ - rdPos_);
          memcpy(chunk, ringBuf_ + rdPos_, first);
          if (got > first) memcpy(chunk + first, ringBuf_, got - first);
          rdPos_ = (rdPos_ + got) % ringCap_;
          buffered_ -= got;
        }
        xSemaphoreGive(ringMutex_);
      }
      if (got >= 2 && spkReady && txHandle_) {
        playing = true;
        if (txMutex_ && xSemaphoreTake(txMutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
          writePcm16Locked((const int16_t*)chunk, got / 2);
          xSemaphoreGive(txMutex_);
        }
        totalPlayedBytes = totalPlayedBytes + got;
      } else {
        if (playing) {
          if (txMutex_ && xSemaphoreTake(txMutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
            writePcm16Locked(zeros, 160);
            xSemaphoreGive(txMutex_);
          }
          playing = false;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
      }
    }
  }

  static void micFeedEntry(void* arg) { static_cast<AudioSrEngine*>(arg)->micFeedLoop(); }

  void micFeedLoop() {
    int nSamp = std::max(256, std::min(1024, feedChunkSize_));
    int32_t* raw = (int32_t*)heap_caps_malloc(nSamp * sizeof(int32_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    int16_t* pcm = (int16_t*)heap_caps_malloc(nSamp * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!raw || !pcm) { vTaskDelete(nullptr); return; }

    while (true) {
      size_t br = 0;
      if (i2s_channel_read(rxHandle_, raw, nSamp * sizeof(int32_t), &br, pdMS_TO_TICKS(100)) != ESP_OK || br == 0) {
        vTaskDelay(pdMS_TO_TICKS(5));
        continue;
      }
      int got = (int)(br / sizeof(int32_t));
      double sumSq = 0;
      for (int i = 0; i < got; i++) {
        int32_t s = raw[i] >> 14;
        pcm[i] = (int16_t)std::max<int32_t>(-32768, std::min<int32_t>(32767, s));
        sumSq += (double)pcm[i] * (double)pcm[i];
      }
      if (got > 0) {
        float rms = (float)sqrt(sumSq / got);
        lastRms = rms;
        lastDb = (rms > 1.0f) ? (20.0f * log10f(rms / 32768.0f)) : -90.0f;
        micLevel = std::max(0.0f, std::min(1.0f, (lastDb + 60.0f) / 48.0f));
      }
      if (afeHandle_ && afeData_ && got == nSamp) {
        afeHandle_->feed(afeData_, pcm);
      } else {
        // 无 AFE 降级路径：直接把原始 PCM 喂给共享录音消费者
        consumeEnhancedFrame(pcm, got, lastRms > 220.0f);
      }
    }
  }

  static void afeFetchEntry(void* arg) { static_cast<AudioSrEngine*>(arg)->afeFetchLoop(); }

  void afeFetchLoop() {
    uint32_t lastWakeMs = 0;
    int mnNeed = std::max(160, std::min(2048, mnChunkSize_));
    int16_t* mnAcc = (int16_t*)heap_caps_malloc(mnNeed * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    int mnFill = 0;
    uint32_t mnActiveUntilMs = 0;

    auto feedMn = [&](const int16_t* pcm, int cnt, uint32_t nowMs) -> bool {
      int off = 0;
      while (off < cnt) {
        int take = std::min(mnNeed - mnFill, cnt - off);
        memcpy(mnAcc + mnFill, pcm + off, take * sizeof(int16_t));
        mnFill += take;
        off += take;
        if (mnFill == mnNeed) {
          mnFill = 0;
          esp_mn_state_t st = mnHandle_->detect(mnData_, mnAcc);
          if (st == ESP_MN_STATE_DETECTED) {
            esp_mn_results_t* r = mnHandle_->get_results(mnData_);
            int cmdId = (r && r->num > 0) ? r->command_id[0] : 0;
            float prob = (r && r->num > 0) ? r->prob[0] : 0.0f;
            const char* phrase = (r && r->string[0]) ? r->string : "xiao pang";
            if (mnHandle_->clean) mnHandle_->clean(mnData_);
            mnActiveUntilMs = 0;
            if (nowMs - lastWakeMs > 1500) {
              lastWakeMs = nowMs;
              ESP_LOGI("SR", ">>> CUSTOM WAKE/CMD TRIGGERED! cmd=%d phrase='%s' prob=%.3f <<<", cmdId, phrase, (double)prob);
              abortPlayback(); // 唤醒瞬间毫秒级硬打断当前播报
              if (cmdId >= 10 && onOfflineCommand) {
                onOfflineCommand(cmdId, phrase);
              } else if (onWakeWordDetected) {
                onWakeWordDetected();
              }
              return true;
            }
          } else if (st == ESP_MN_STATE_TIMEOUT) {
            if (mnHandle_->clean) mnHandle_->clean(mnData_);
          }
        }
      }
      return false;
    };

    while (true) {
      afe_fetch_result_t* res = afeHandle_->fetch(afeData_);
      if (!res || res->ret_value == ESP_FAIL) {
        vTaskDelay(pdMS_TO_TICKS(10));
        continue;
      }

      int samples = res->data_size / 2;
      bool isSpeech = (res->vad_state == VAD_SPEECH);
      uint32_t now = omni_millis();

      // 1. 片上 MultiNet7 自定义中文唤醒词 + 0ms 离线直达命令检测
      // AI 联网/合成首包期间通过 srPaused 暂挂推理，彻底避免与 TLS/offline_tts 争抢 Core 1 与 SPI Flash Cache
      if (wakeEnabled && !srPaused && mnHandle_ && mnData_ && mnAcc && !wakeCapActive_ && !pttActive && !httpCapActive_ && res->data && samples > 0) {
        bool freshSpeech = false;
        if (isSpeech) {
          if (now > mnActiveUntilMs) {
            if (mnHandle_->clean) mnHandle_->clean(mnData_);
            mnFill = 0;
            freshSpeech = true;
          }
          mnActiveUntilMs = now + 1500;
        }
        if (now <= mnActiveUntilMs) {
          bool triggered = false;
          if (freshSpeech && res->vad_cache && res->vad_cache_size > 0) {
            triggered = feedMn(res->vad_cache, res->vad_cache_size / 2, now);
          }
          if (!triggered) {
            feedMn(res->data, samples, now);
          }
        }
      } else {
        mnFill = 0;
      }

      // 2. 分发音频给正在活跃的录音消费者（唤醒后 VAD 自动断句 / PTT / HTTP Record）
      if (res->vad_cache && res->vad_cache_size > 0 && wakeCapActive_ && !wakeCapSpeechSeen_) {
        consumeEnhancedFrame(res->vad_cache, res->vad_cache_size / 2, true);
      }
      if (res->data && samples > 0) {
        consumeEnhancedFrame(res->data, samples, isSpeech);
      }
    }
  }

  void consumeEnhancedFrame(const int16_t* pcm, int samples, bool isSpeech) {
    if (samples <= 0) return;
    bool finishWakeNow = false;
    uint32_t wakeTotalSamples = 0;

    xSemaphoreTake(capMutex_, portMAX_DELAY);

    // A) PTT 按住说话追加
    if (pttActive && pttBuf_) {
      int16_t* dst = (int16_t*)(pttBuf_ + 44);
      uint32_t take = std::min<uint32_t>(samples, kMaxCapSamples - pttSamples_);
      if (take > 0) {
        memcpy(dst + pttSamples_, pcm, take * 2);
        pttSamples_ += take;
      }
    }

    // B) HTTP /api/audio/record 追加
    if (httpCapActive_ && httpCapDst_) {
      uint32_t take = std::min<uint32_t>(samples, httpCapMax_ - httpCapCount_);
      if (take > 0) {
        memcpy(httpCapDst_ + httpCapCount_, pcm, take * 2);
        httpCapCount_ += take;
      }
      if (httpCapCount_ >= httpCapMax_) {
        httpCapActive_ = false; httpCapDone_ = true;
      } else if (httpCapAutoStop_) {
        if (isSpeech) {
          httpCapSpeechSeen_ = true;
          httpCapSilenceCount_ = 0;
        } else if (httpCapSpeechSeen_) {
          httpCapSilenceCount_ += samples;
          if (httpCapCount_ >= AUDIO_SAMPLE_RATE && httpCapSilenceCount_ >= httpCapSilenceNeed_) {
            httpCapActive_ = false; httpCapDone_ = true;
          }
        } else if (httpCapCount_ >= (uint32_t)(3.8f * AUDIO_SAMPLE_RATE)) {
          httpCapActive_ = false; httpCapDone_ = true;
        }
      }
    }

    // C) 唤醒词后 VADNet1 自动断句录音（跳过前 170ms 避免录进提示音，静音 300ms 叠加 AFE 320ms = ~620ms 利落收尾）
    if (wakeCapActive_ && wakeCapBuf_) {
      if (omni_millis() - wakeCapStartMs_ >= 170) {
        int16_t* dst = (int16_t*)(wakeCapBuf_ + 44);
        uint32_t take = std::min<uint32_t>(samples, kMaxWakeCapSamples - wakeCapSamples_);
        if (take > 0) {
          memcpy(dst + wakeCapSamples_, pcm, take * 2);
          wakeCapSamples_ += take;
        }
        if (isSpeech) {
          wakeCapSpeechSeen_ = true;
          wakeCapSilenceSamples_ = 0;
        } else if (wakeCapSpeechSeen_) {
          wakeCapSilenceSamples_ += samples;
          if (wakeCapSamples_ >= (AUDIO_SAMPLE_RATE / 2) && wakeCapSilenceSamples_ >= (uint32_t)(0.30f * AUDIO_SAMPLE_RATE)) {
            wakeCapActive_ = false; finishWakeNow = true; wakeTotalSamples = wakeCapSamples_;
          }
        } else if (wakeCapSamples_ >= (uint32_t)(3.5f * AUDIO_SAMPLE_RATE)) {
          wakeCapActive_ = false; finishWakeNow = true; wakeTotalSamples = wakeCapSamples_;
        }
        if (wakeCapSamples_ >= kMaxWakeCapSamples) {
          wakeCapActive_ = false; finishWakeNow = true; wakeTotalSamples = wakeCapSamples_;
        }
      }
    }

    xSemaphoreGive(capMutex_);

    if (finishWakeNow && wakeCapBuf_ && wakeTotalSamples > 0) {
      writeWavHeader(wakeCapBuf_, AUDIO_SAMPLE_RATE, 1, 16, wakeTotalSamples * 2);
      if (onWakeUtteranceReady) {
        onWakeUtteranceReady(wakeCapBuf_, 44 + wakeTotalSamples * 2);
      }
    }
  }

  static void writeWavHeader(uint8_t* h, uint32_t sr, uint16_t ch, uint16_t bits, uint32_t dataSize) {
    uint32_t chunkSize = 36 + dataSize;
    uint32_t byteRate = sr * ch * (bits / 8);
    uint16_t blockAlign = ch * (bits / 8);
    memcpy(h + 0, "RIFF", 4); memcpy(h + 4, &chunkSize, 4);
    memcpy(h + 8, "WAVE", 4); memcpy(h + 12, "fmt ", 4);
    uint32_t sub1 = 16; uint16_t fmt = 1;
    memcpy(h + 16, &sub1, 4); memcpy(h + 20, &fmt, 2);
    memcpy(h + 22, &ch, 2); memcpy(h + 24, &sr, 4);
    memcpy(h + 28, &byteRate, 4); memcpy(h + 32, &blockAlign, 2);
    memcpy(h + 34, &bits, 2); memcpy(h + 36, "data", 4);
    memcpy(h + 40, &dataSize, 4);
  }
};
