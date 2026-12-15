#pragma once
/**
 * nvs_store.h — 纯 ESP-IDF NVS 持久化工具类（极简替代 Arduino Preferences）
 */

#include <stdint.h>
#include <string>
#include "nvs_flash.h"
#include "nvs.h"

class NvsStore {
 public:
  bool begin(const char* ns = "omni") {
    esp_err_t err = nvs_open(ns, NVS_READWRITE, &handle_);
    opened_ = (err == ESP_OK);
    return opened_;
  }

  std::string getString(const char* key, const std::string& def = "") {
    if (!opened_) return def;
    size_t len = 0;
    if (nvs_get_str(handle_, key, nullptr, &len) != ESP_OK || len == 0) return def;
    std::string out(len, '\0');
    if (nvs_get_str(handle_, key, out.data(), &len) != ESP_OK) return def;
    if (!out.empty() && out.back() == '\0') out.pop_back();
    return out;
  }

  void putString(const char* key, const std::string& val) {
    if (!opened_) return;
    nvs_set_str(handle_, key, val.c_str());
    nvs_commit(handle_);
  }

  int32_t getInt(const char* key, int32_t def = 0) {
    if (!opened_) return def;
    int32_t v = def;
    if (nvs_get_i32(handle_, key, &v) != ESP_OK) return def;
    return v;
  }

  void putInt(const char* key, int32_t val) {
    if (!opened_) return;
    nvs_set_i32(handle_, key, val);
    nvs_commit(handle_);
  }

  bool getBool(const char* key, bool def = false) {
    if (!opened_) return def;
    uint8_t v = def ? 1 : 0;
    if (nvs_get_u8(handle_, key, &v) != ESP_OK) return def;
    return v != 0;
  }

  void putBool(const char* key, bool val) {
    if (!opened_) return;
    nvs_set_u8(handle_, key, val ? 1 : 0);
    nvs_commit(handle_);
  }

  void remove(const char* key) {
    if (!opened_) return;
    nvs_erase_key(handle_, key);
    nvs_commit(handle_);
  }

 private:
  nvs_handle_t handle_ = 0;
  bool opened_ = false;
};
