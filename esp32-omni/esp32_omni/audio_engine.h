#pragma once
/**
 * audio_engine.h — ESP-IDF v5 原生 I2S + FreeRTOS Core 0 异步流式可打断音频引擎（v1.2.0-omni）
 *
 * 架构亮点：
 * 1. Core 0 独立 FreeRTOS 音频播报任务 + 1 MB PSRAM 环形缓冲区（可缓存 32 秒 16kHz PCM），
 *    与 Core 1 的 HTTP / OLED 动画 / 物理按键完全并行，零阻塞；
 * 2. F5 边传边播：首块 PCM 抵达 <20 ms 即开声，支持多句无缝续播（stream_chunk）；
 * 3. F3 瞬时硬打断（Barge-in）：按 BOOT/TOUCH 或调用 /api/audio/stop 后 <=20 ms 内掐断播报并清空缓冲；
 * 4. 完整保留 F2 动态静音自动停录、F4 PTT 按住说话、F8 音频环回测试与 Simplex/Duplex 切换。
 */

#include <Arduino.h>
#include <driver/i2s_std.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <math.h>
#include "hw_config.h"

class AudioEngine {
 public:
  bool spkReady = false;
  bool micReady = false;
  bool duplexMode = false;
  int volume = 65;
  int lastNonZeroVol = 65;
  float lastRms = 0.0f;
  float lastDb = -90.0f;
  float micLevel = 0.0f;

  // 异步流式播放状态（Core 0 实时更新，Core 1 只读展示）
  volatile bool playing = false;
  volatile uint32_t streamGen = 1;
  volatile uint32_t totalPlayedBytes = 0;

  // PTT 按住说话 PSRAM 异步录音缓冲区（最大 15 秒）
  bool pttActive = false;
  bool pttReady = false;
  uint32_t pttStartMs = 0;
  uint32_t pttDurationMs = 0;

  bool begin(bool duplex = false) {
    stop();
    duplexMode = duplex;

    if (!ringMutex_) ringMutex_ = xSemaphoreCreateMutex();
    if (!txMutex_) txMutex_ = xSemaphoreCreateMutex();
    if (!ringBuf_) {
      ringBuf_ = (uint8_t*)heap_caps_malloc(kRingCap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!ringBuf_) ringBuf_ = (uint8_t*)malloc(32768);
      ringCap_ = ringBuf_ ? (heap_caps_get_allocated_size(ringBuf_) >= kRingCap ? kRingCap : 32768) : 0;
    }

    if (duplexMode) {
      i2s_chan_config_t chanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
      chanCfg.auto_clear = true;
      if (i2s_new_channel(&chanCfg, &txHandle_, &rxHandle_) == ESP_OK) {
        i2s_std_config_t stdCfg = {
          .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
          .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
          .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)PIN_MIC_SCK,
            .ws   = (gpio_num_t)PIN_MIC_WS,
            .dout = (gpio_num_t)PIN_SPK_DOUT,
            .din  = (gpio_num_t)PIN_MIC_DIN,
            .invert_flags = {false, false, false},
          },
        };
        stdCfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
        if (i2s_channel_init_std_mode(txHandle_, &stdCfg) == ESP_OK &&
            i2s_channel_enable(txHandle_) == ESP_OK) {
          spkReady = true;
        }
        if (i2s_channel_init_std_mode(rxHandle_, &stdCfg) == ESP_OK &&
            i2s_channel_enable(rxHandle_) == ESP_OK) {
          micReady = true;
        }
      }
    } else {
      // Simplex 双独立通道（32-bit 槽位锁定 MAX98357A 64x BCLK）
      i2s_chan_config_t txChanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
      txChanCfg.auto_clear = true;
      if (i2s_new_channel(&txChanCfg, &txHandle_, nullptr) == ESP_OK) {
        i2s_std_config_t txCfg = {
          .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
          .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
          .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)PIN_SPK_BCLK,
            .ws   = (gpio_num_t)PIN_SPK_LRCK,
            .dout = (gpio_num_t)PIN_SPK_DOUT,
            .din  = I2S_GPIO_UNUSED,
            .invert_flags = {false, false, false},
          },
        };
        txCfg.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;
        if (i2s_channel_init_std_mode(txHandle_, &txCfg) == ESP_OK &&
            i2s_channel_enable(txHandle_) == ESP_OK) {
          spkReady = true;
        }
      }

      i2s_chan_config_t rxChanCfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
      if (i2s_new_channel(&rxChanCfg, nullptr, &rxHandle_) == ESP_OK) {
        i2s_std_config_t rxCfg = {
          .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
          .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
          .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)PIN_MIC_SCK,
            .ws   = (gpio_num_t)PIN_MIC_WS,
            .dout = I2S_GPIO_UNUSED,
            .din  = (gpio_num_t)PIN_MIC_DIN,
            .invert_flags = {false, false, false},
          },
        };
        rxCfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
        if (i2s_channel_init_std_mode(rxHandle_, &rxCfg) == ESP_OK &&
            i2s_channel_enable(rxHandle_) == ESP_OK) {
          micReady = true;
        }
      }
    }

    // 启动 Core 0 独立异步流式播报任务（仅启动一次）
    if (spkReady && !playTask_) {
      xTaskCreatePinnedToCore(playTaskEntry, "omni_audio_tx", 4096, this, 4, &playTask_, 0);
    }
    return spkReady || micReady;
  }

  void stop() {
    abortPlayback();
    delay(25);
    if (txMutex_) xSemaphoreTake(txMutex_, pdMS_TO_TICKS(500));
    if (txHandle_) {
      i2s_channel_disable(txHandle_);
      i2s_del_channel(txHandle_);
      txHandle_ = nullptr;
    }
    if (rxHandle_) {
      i2s_channel_disable(rxHandle_);
      i2s_del_channel(rxHandle_);
      rxHandle_ = nullptr;
    }
    spkReady = false;
    micReady = false;
    if (txMutex_) xSemaphoreGive(txMutex_);
  }

  // F3: 瞬时硬打断当前异步流式播报（<=20 ms 生效）
  bool abortPlayback() {
    bool wasPlaying = playing || (getBufferedBytes() > 0);
    streamGen++;
    abortReq_ = true;
    if (ringMutex_ && xSemaphoreTake(ringMutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
      rdPos_ = 0;
      wrPos_ = 0;
      buffered_ = 0;
      xSemaphoreGive(ringMutex_);
    }
    return wasPlaying;
  }

  // F5: 开始新流（clearPrev=true 时立即打断旧播报）并返回当前 streamGen
  uint32_t beginStream(bool clearPrev = true) {
    if (clearPrev) {
      abortPlayback();
      abortReq_ = false;
    }
    return streamGen;
  }

  // F5: 向 PSRAM 环形缓冲压入原始 16kHz 16-bit PCM 切片（边传边播，若被打断立即中止）
  size_t pushStreamPcm(const uint8_t* data, size_t len, uint32_t expectedGen) {
    if (!spkReady || !ringBuf_ || ringCap_ < 1024 || !data || len == 0) return 0;
    size_t pushed = 0;
    uint32_t waitStart = millis();
    while (pushed < len) {
      if (expectedGen != streamGen) break; // 已被打断
      if (xSemaphoreTake(ringMutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
        size_t freeSpace = ringCap_ - buffered_;
        // 对齐偶数字节（16-bit sample）
        size_t avail = min(freeSpace, len - pushed);
        if (avail > 0) {
          size_t first = min(avail, ringCap_ - wrPos_);
          memcpy(ringBuf_ + wrPos_, data + pushed, first);
          if (avail > first) {
            memcpy(ringBuf_, data + pushed + first, avail - first);
          }
          wrPos_ = (wrPos_ + avail) % ringCap_;
          buffered_ += avail;
          pushed += avail;
          playing = true;
          waitStart = millis();
        }
        xSemaphoreGive(ringMutex_);
      }
      if (pushed < len) {
        if (millis() - waitStart > 8000) break;
        vTaskDelay(pdMS_TO_TICKS(8));
      }
    }
    return pushed;
  }

  size_t getBufferedBytes() const {
    return buffered_;
  }

  void setVolume(int v) {
    volume = constrain(v, 0, 100);
    if (volume > 0) lastNonZeroVol = volume;
  }

  bool toggleMute() {
    if (volume > 0) {
      lastNonZeroVol = volume;
      volume = 0;
      return true;
    } else {
      volume = (lastNonZeroVol > 0) ? lastNonZeroVol : 65;
      return false;
    }
  }

  void playTone(int freqHz, int durMs) {
    if (!spkReady || volume <= 0 || durMs <= 0) return;
    if (freqHz <= 0) { delay(durMs); return; }
    const int totalSamples = (AUDIO_SAMPLE_RATE * durMs) / 1000;
    const float gain = (volume / 100.0f) * 0.45f;
    const int fade = min(160, totalSamples / 6);
    int16_t buf[256];
    int pos = 0;
    while (pos < totalSamples) {
      int n = min(256, totalSamples - pos);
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

  void playPreset(const String& preset) {
    if (preset == "boot") {
      playTone(523, 85); playTone(659, 85); playTone(784, 110); playTone(1047, 160);
    } else if (preset == "notify") {
      playTone(880, 75); delay(25); playTone(1175, 110);
    } else if (preset == "ptt_start") {
      playTone(988, 55);
    } else if (preset == "ptt_stop") {
      playTone(659, 50);
    } else if (preset == "abort") {
      playTone(520, 45);
    } else if (preset == "success") {
      playTone(659, 80); playTone(880, 80); playTone(1319, 140);
    } else if (preset == "alert") {
      for (int i = 0; i < 3; i++) { playTone(1400, 90); delay(60); }
    } else if (preset == "error") {
      playTone(440, 120); playTone(311, 180);
    } else if (preset == "click") {
      playTone(1200, 24);
    } else {
      playTone(800, 110);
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
      size_t n = min<size_t>(128, samples - off);
      writePcm16(zeros, n);
      off += n;
    }
  }

  bool sampleMicLevel() {
    if (!micReady || !rxHandle_) return false;
    int32_t raw[128];
    size_t bytesRead = 0;
    if (i2s_channel_read(rxHandle_, raw, sizeof(raw), &bytesRead, pdMS_TO_TICKS(25)) != ESP_OK || bytesRead < 16) {
      return false;
    }
    size_t n = bytesRead / sizeof(int32_t);
    double sumSq = 0.0;
    for (size_t i = 0; i < n; i++) {
      int32_t s = raw[i] >> 14;
      sumSq += (double)s * (double)s;
    }
    float rms = (float)sqrt(sumSq / (double)n);
    lastRms = rms;
    lastDb = (rms > 1.0f) ? (20.0f * log10f(rms / 32768.0f)) : -90.0f;
    micLevel = constrain((lastDb + 60.0f) / 48.0f, 0.0f, 1.0f);
    return true;
  }

  uint8_t* recordWavPsram(float maxSeconds, size_t& outLen, bool autoStop = false,
                          int silenceMs = 900, float speechRmsThresh = 220.0f) {
    outLen = 0;
    if (!micReady || !rxHandle_) return nullptr;
    maxSeconds = constrain(maxSeconds, 0.4f, 20.0f);
    const uint32_t maxSamples = (uint32_t)(maxSeconds * (float)AUDIO_SAMPLE_RATE);
    const uint32_t minSamples = (uint32_t)(1.1f * (float)AUDIO_SAMPLE_RATE);
    const uint32_t noSpeechTimeoutSamples = (uint32_t)(3.5f * (float)AUDIO_SAMPLE_RATE);
    const uint32_t silenceSamplesNeed = (uint32_t)((constrain(silenceMs, 400, 2500) / 1000.0f) * AUDIO_SAMPLE_RATE);

    const uint32_t wavBytes = 44 + maxSamples * sizeof(int16_t);
    uint8_t* wav = (uint8_t*)heap_caps_malloc(wavBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wav) wav = (uint8_t*)malloc(wavBytes);
    if (!wav) return nullptr;

    int16_t* dst = (int16_t*)(wav + 44);
    int32_t raw[256];
    uint32_t collected = 0;

    for (int d = 0; d < 4; d++) {
      size_t br = 0;
      i2s_channel_read(rxHandle_, raw, sizeof(raw), &br, pdMS_TO_TICKS(15));
    }

    bool speechDetected = false;
    uint32_t trailingSilence = 0;
    float noiseFloor = 80.0f;
    int floorFrames = 0;

    while (collected < maxSamples) {
      uint32_t want = min<uint32_t>(256, maxSamples - collected);
      size_t br = 0;
      if (i2s_channel_read(rxHandle_, raw, want * sizeof(int32_t), &br, pdMS_TO_TICKS(200)) != ESP_OK || br == 0) {
        break;
      }
      uint32_t got = br / sizeof(int32_t);
      double sumSq = 0.0;
      for (uint32_t i = 0; i < got && collected < maxSamples; i++) {
        int32_t s = raw[i] >> 14;
        int16_t clamped = (int16_t)constrain(s, -32768, 32767);
        dst[collected++] = clamped;
        sumSq += (double)clamped * (double)clamped;
      }

      if (autoStop && got > 0) {
        float frameRms = (float)sqrt(sumSq / (double)got);
        if (floorFrames < 8) {
          noiseFloor = (noiseFloor * floorFrames + frameRms) / (floorFrames + 1);
          floorFrames++;
        } else {
          float dynStart = max(speechRmsThresh, noiseFloor * 2.4f);
          float dynStop = max(speechRmsThresh * 0.55f, noiseFloor * 1.45f);
          if (frameRms >= dynStart) {
            speechDetected = true;
            trailingSilence = 0;
          } else if (speechDetected) {
            if (frameRms < dynStop) {
              trailingSilence += got;
              if (collected >= minSamples && trailingSilence >= silenceSamplesNeed) {
                break;
              }
            } else {
              trailingSilence = 0;
            }
          } else if (collected >= noSpeechTimeoutSamples) {
            break;
          }
        }
      }
    }

    uint32_t dataBytes = collected * sizeof(int16_t);
    writeWavHeader(wav, AUDIO_SAMPLE_RATE, 1, 16, dataBytes);
    outLen = 44 + dataBytes;
    return wav;
  }

  bool startPttRecord() {
    if (!micReady || !rxHandle_) return false;
    abortPlayback(); // 按住说话瞬间打断正在播放的语音
    static const uint32_t kMaxPttSamples = AUDIO_SAMPLE_RATE * 15;
    if (!pttBuf_) {
      pttBuf_ = (uint8_t*)heap_caps_malloc(44 + kMaxPttSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!pttBuf_) return false;

    int32_t raw[256];
    for (int d = 0; d < 4; d++) {
      size_t br = 0;
      i2s_channel_read(rxHandle_, raw, sizeof(raw), &br, pdMS_TO_TICKS(10));
    }

    pttMaxSamples_ = kMaxPttSamples;
    pttSamples_ = 0;
    pttActive = true;
    pttReady = false;
    pttStartMs = millis();
    pttDurationMs = 0;
    return true;
  }

  bool pumpPttRecord() {
    if (!pttActive || !pttBuf_ || !rxHandle_) return false;
    if (pttSamples_ >= pttMaxSamples_) {
      stopPttRecord();
      return false;
    }
    int32_t raw[256];
    uint32_t want = min<uint32_t>(256, pttMaxSamples_ - pttSamples_);
    size_t br = 0;
    if (i2s_channel_read(rxHandle_, raw, want * sizeof(int32_t), &br, pdMS_TO_TICKS(15)) == ESP_OK && br > 0) {
      int16_t* dst = (int16_t*)(pttBuf_ + 44);
      uint32_t got = br / sizeof(int32_t);
      double sumSq = 0.0;
      for (uint32_t i = 0; i < got && pttSamples_ < pttMaxSamples_; i++) {
        int32_t s = raw[i] >> 14;
        int16_t clamped = (int16_t)constrain(s, -32768, 32767);
        dst[pttSamples_++] = clamped;
        sumSq += (double)clamped * (double)clamped;
      }
      if (got > 0) {
        float rms = (float)sqrt(sumSq / (double)got);
        lastRms = rms;
        lastDb = (rms > 1.0f) ? (20.0f * log10f(rms / 32768.0f)) : -90.0f;
        micLevel = constrain((lastDb + 60.0f) / 48.0f, 0.0f, 1.0f);
      }
    }
    return true;
  }

  uint32_t stopPttRecord() {
    if (!pttActive) return pttDurationMs;
    pttActive = false;
    uint32_t dataBytes = pttSamples_ * sizeof(int16_t);
    if (pttBuf_ && pttSamples_ > 0) {
      writeWavHeader(pttBuf_, AUDIO_SAMPLE_RATE, 1, 16, dataBytes);
      pttReady = true;
    } else {
      pttReady = false;
    }
    pttDurationMs = (pttSamples_ * 1000UL) / AUDIO_SAMPLE_RATE;
    return pttDurationMs;
  }

  const uint8_t* getPttWav(size_t& outLen) const {
    if (!pttReady || !pttBuf_ || pttSamples_ == 0) {
      outLen = 0;
      return nullptr;
    }
    outLen = 44 + pttSamples_ * sizeof(int16_t);
    return pttBuf_;
  }

  void clearPttReady() { pttReady = false; }

  bool runLoopback(float sec, float& outRms, int& outPeak, float& outDurSec) {
    outRms = 0; outPeak = 0; outDurSec = 0;
    if (!micReady || !spkReady) return false;
    abortPlayback();
    size_t wavLen = 0;
    uint8_t* wav = recordWavPsram(constrain(sec, 0.8f, 8.0f), wavLen, false);
    if (!wav || wavLen <= 44) {
      if (wav) free(wav);
      return false;
    }
    size_t samples = (wavLen - 44) / sizeof(int16_t);
    const int16_t* pcm = (const int16_t*)(wav + 44);
    double sumSq = 0.0;
    int pk = 0;
    for (size_t i = 0; i < samples; i++) {
      int a = abs((int)pcm[i]);
      if (a > pk) pk = a;
      sumSq += (double)pcm[i] * (double)pcm[i];
    }
    outRms = (samples > 0) ? (float)sqrt(sumSq / (double)samples) : 0.0f;
    outPeak = pk;
    outDurSec = (float)samples / (float)AUDIO_SAMPLE_RATE;

    delay(120);
    writePcm16(pcm, samples);
    writeSilence(256);
    free(wav);
    return true;
  }

 private:
  static constexpr size_t kRingCap = 1024 * 1024; // 1 MB PSRAM 环形流缓冲（~32 秒语音）
  i2s_chan_handle_t txHandle_ = nullptr;
  i2s_chan_handle_t rxHandle_ = nullptr;

  SemaphoreHandle_t ringMutex_ = nullptr;
  SemaphoreHandle_t txMutex_ = nullptr;
  TaskHandle_t playTask_ = nullptr;

  uint8_t* ringBuf_ = nullptr;
  size_t ringCap_ = 0;
  size_t rdPos_ = 0;
  size_t wrPos_ = 0;
  volatile size_t buffered_ = 0;
  volatile bool abortReq_ = false;

  uint8_t* pttBuf_ = nullptr;
  uint32_t pttMaxSamples_ = 0;
  uint32_t pttSamples_ = 0;

  void writePcm16Locked(const int16_t* samples, size_t count) {
    if (!spkReady || !txHandle_ || count == 0) return;
    float norm = volume / 100.0f;
    float scale = norm * norm;
    size_t written = 0;
    int32_t tmp[320];
    size_t off = 0;
    while (off < count) {
      size_t n = min<size_t>(320, count - off);
      for (size_t i = 0; i < n; i++) {
        int32_t v = (int32_t)((float)samples[off + i] * scale);
        tmp[i] = v << 16;
      }
      i2s_channel_write(txHandle_, tmp, n * sizeof(int32_t), &written, pdMS_TO_TICKS(400));
      off += n;
    }
  }

  static void playTaskEntry(void* arg) {
    static_cast<AudioEngine*>(arg)->playTaskLoop();
  }

  // Core 0 独立异步流式播报循环：20 ms 切片喂 I2S，打断响应 <= 20 ms
  void playTaskLoop() {
    uint8_t chunk[640]; // 320 samples = 20 ms @ 16kHz 16-bit mono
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
        size_t avail = buffered_ & ~size_t(1); // 保证偶数字节
        if (avail > 0) {
          got = min(sizeof(chunk), avail);
          size_t first = min(got, ringCap_ - rdPos_);
          memcpy(chunk, ringBuf_ + rdPos_, first);
          if (got > first) {
            memcpy(chunk + first, ringBuf_, got - first);
          }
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
        totalPlayedBytes += got;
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

  static void writeWavHeader(uint8_t* h, uint32_t sr, uint16_t ch, uint16_t bits, uint32_t dataSize) {
    uint32_t chunkSize = 36 + dataSize;
    uint32_t byteRate = sr * ch * (bits / 8);
    uint16_t blockAlign = ch * (bits / 8);
    memcpy(h + 0, "RIFF", 4);
    memcpy(h + 4, &chunkSize, 4);
    memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4);
    uint32_t sub1 = 16; uint16_t fmt = 1;
    memcpy(h + 16, &sub1, 4);
    memcpy(h + 20, &fmt, 2);
    memcpy(h + 22, &ch, 2);
    memcpy(h + 24, &sr, 4);
    memcpy(h + 28, &byteRate, 4);
    memcpy(h + 32, &blockAlign, 2);
    memcpy(h + 34, &bits, 2);
    memcpy(h + 36, "data", 4);
    memcpy(h + 40, &dataSize, 4);
  }
};
