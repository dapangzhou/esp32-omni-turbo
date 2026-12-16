#pragma once
/**
 * ble_hid.h — 基于 ESP-IDF v5.5 官方 esp_hid + NimBLE 协议栈的复合 BLE HID 外设
 *
 * 严格遵循蓝牙 HOGP 规范（DIS + BAS + SPS + HID + SM_LVL=2 强制链路加密）：
 * - Report ID 1: Digitizer Pen 5 字节绝对坐标触控（带 Physical Min/Max 0..32767，Android 14/15 直接映射全屏触屏）；
 * - Report ID 2: 标准 8 字节 HID 键盘 + 1 字节 LED 输出报告（兼容 Android Meta+Enter 回桌面 / Esc 返回 / ASCII 输入）；
 * - Report ID 3: 标准 TinyUSB 16-bit Consumer Control 2 字节媒体键（音量 / 播放暂停 / 切歌 / 静音）；
 * - 内置 NimBLE NVS 持久绑定 + 重复配对清旧键自愈 + 低延迟连接参数协商 + 全链路加密/发包诊断。
 */

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <algorithm>
#include <string>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_hidd.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_gap.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "hw_config.h"

extern "C" void ble_store_config_init(void);

static const uint8_t OMNI_IDF_HID_REPORT_MAP[] = {
  // Report ID 1: Digitizer Pen (5 bytes: flags[bit0=Tip, bit1=InRange], xL, xH, yL, yH)
  // 带 Physical Min/Max (0x35 0x00 0x46 0xFF 0x7F)，Android 14/15 识别为全屏直接触摸设备
  0x05, 0x0D, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x01,
  0x09, 0x20, 0xA1, 0x00,
  0x09, 0x42, 0x09, 0x32, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
  0x95, 0x06, 0x81, 0x03,
  0x05, 0x01, 0x09, 0x30, 0x09, 0x31,
  0x15, 0x00, 0x26, 0xFF, 0x7F,
  0x35, 0x00, 0x46, 0xFF, 0x7F,
  0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
  0xC0, 0xC0,

  // Report ID 2: Standard Keyboard (8 bytes input + 1 byte LED output)
  0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x02,
  0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
  0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
  0x95, 0x05, 0x75, 0x01, 0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x91, 0x02,
  0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
  0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
  0xC0,

  // Report ID 3: Standard TinyUSB Consumer Control (2 bytes little-endian usage 0x0000..0x03FF)
  0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x03,
  0x15, 0x00, 0x26, 0xFF, 0x03, 0x19, 0x00, 0x2A, 0xFF, 0x03, 0x75, 0x10, 0x95, 0x01, 0x81, 0x00,
  0xC0
};

class OmniBleHid {
 public:
  bool enabled = false;
  bool connected = false;
  int lastNotifyRc = 0;

  void begin(const char* devName = OMNI_BLE_NAME) {
    if (enabled) return;
    devName_ = devName;
    inst_ = this;

    esp_err_t rc = nimble_port_init();
    if (rc != ESP_OK) {
      ESP_LOGW("BLE_HID", "nimble_port_init failed: %d", rc);
      return;
    }

    // Just Works + LE Secure Connections + NVS 持久绑定（匹配 CONFIG_BT_NIMBLE_SM_LVL=2，无需输配对码）
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

    static const esp_hid_raw_report_map_t reportMaps[1] = {
      { .data = OMNI_IDF_HID_REPORT_MAP, .len = sizeof(OMNI_IDF_HID_REPORT_MAP) }
    };
    static esp_hid_device_config_t hidCfg = {};
    hidCfg.vendor_id = 0x303A;   // 乐鑫通用 VID，避免被 hid-apple 驱动拦截
    hidCfg.product_id = 0x8420;
    hidCfg.version = 0x0103;
    hidCfg.device_name = devName_.c_str();
    hidCfg.manufacturer_name = "ESP32 Omni";
    hidCfg.serial_number = "OMNI-S3-01";
    hidCfg.report_maps = (esp_hid_raw_report_map_t*)reportMaps;
    hidCfg.report_maps_len = 1;

    // 初始化官方 esp_hid（自动注册 GAP/GATT/SPS/BAS/DIS/HID 及全部 0x2907/0x2908 描述符）
    rc = esp_hidd_dev_init(&hidCfg, ESP_HID_TRANSPORT_BLE, hiddEventCb, &hidDev_);
    if (rc != ESP_OK) {
      ESP_LOGE("BLE_HID", "esp_hidd_dev_init failed: %d", rc);
      return;
    }

    ble_svc_gap_device_name_set(devName_.c_str());
    ble_svc_gap_device_appearance_set(0x03C2); // HID Digital Pen / Pointer

    ble_store_config_init();
    nimble_port_freertos_init(hostTask);
    enabled = true;
  }

  std::string debugJson() const {
    bool enc = false, bonded = false;
    int keySize = 0, itvlMs = 0, mtu = 0;
    if (connHandle_ != BLE_HS_CONN_HANDLE_NONE) {
      struct ble_gap_conn_desc desc;
      if (ble_gap_conn_find(connHandle_, &desc) == 0) {
        enc = desc.sec_state.encrypted != 0;
        bonded = desc.sec_state.bonded != 0;
        keySize = desc.sec_state.key_size;
        itvlMs = (int)(desc.conn_itvl * 1.25f);
      }
      mtu = ble_att_mtu(connHandle_);
    }
    char subStr[96];
    int p = 0;
    p += snprintf(subStr + p, sizeof(subStr) - p, "[");
    for (int i = 0; i < subCount_ && i < MAX_SUBS; i++) {
      p += snprintf(subStr + p, sizeof(subStr) - p, "%s%u", i ? "," : "", (unsigned)subHandles_[i]);
    }
    snprintf(subStr + p, sizeof(subStr) - p, "]");

    char buf[384];
    snprintf(buf, sizeof(buf),
             "{\"enabled\":%s,\"connected\":%s,\"stack\":\"esp_hid\",\"name\":\"%s\","
             "\"conn_handle\":%u,\"encrypted\":%s,\"bonded\":%s,\"key_size\":%d,\"mtu\":%d,\"itvl_ms\":%d,"
             "\"proto\":%u,\"sub_cnt\":%d,\"subs\":%s,"
             "\"tx_ok\":%u,\"tx_fail\":%u,\"last_rc\":%d,\"last_tx_rc\":%d,\"last_tx_h\":%u}",
             enabled ? "true" : "false", connected ? "true" : "false", devName_.c_str(),
             (unsigned)connHandle_, enc ? "true" : "false", bonded ? "true" : "false", keySize, mtu, itvlMs,
             (unsigned)protoMode_, subCount_, subStr,
             (unsigned)txOk_, (unsigned)txFail_, lastNotifyRc, lastTxStatus_, (unsigned)lastTxHandle_);
    return buf;
  }

  // 绝对坐标点击（0.0..1.0 映射到手机全屏；Tip+InRange 同步起落 0x03 -> 0x00，绝无悬停误触）
  bool tapNormalized(float normX, float normY, int holdMs = 40) {
    if (!isReady()) return false;
    uint16_t ax = toAbs(normX);
    uint16_t ay = toAbs(normY);
    bool ok1 = sendPen(0x03, ax, ay);
    vTaskDelay(pdMS_TO_TICKS(std::max(18, std::min(1500, holdMs))));
    bool ok2 = sendPen(0x00, ax, ay);
    return ok1 && ok2;
  }

  // 双击（两次点击间隔 80ms，符合 Android 双击时间窗）
  bool doubleTapNormalized(float normX, float normY, int holdMs = 35) {
    if (!isReady()) return false;
    bool ok = tapNormalized(normX, normY, holdMs);
    vTaskDelay(pdMS_TO_TICKS(80));
    return tapNormalized(normX, normY, holdMs) && ok;
  }

  // 长按（默认 700ms，最高 1500ms）
  bool longPressNormalized(float normX, float normY, int holdMs = 700) {
    return tapNormalized(normX, normY, holdMs);
  }

  // 绝对坐标平滑滑动（支持刷抖音上滑、下滑回看、左右翻页）
  bool swipeNormalized(float nx1, float ny1, float nx2, float ny2, int durMs = 220) {
    if (!isReady()) return false;
    durMs = std::max(80, std::min(1500, durMs));
    uint16_t sx = toAbs(nx1), sy = toAbs(ny1);
    if (!sendPen(0x03, sx, sy)) return false;
    vTaskDelay(pdMS_TO_TICKS(16));

    int steps = std::max(8, std::min(28, durMs / 12));
    int stepDelay = std::max(8, durMs / steps);
    for (int i = 1; i <= steps; i++) {
      float rawT = (float)i / (float)steps;
      float t = 1.0f - (1.0f - rawT) * (1.0f - rawT); // ease-out 拟人缓动
      sendPen(0x03, toAbs(nx1 + (nx2 - nx1) * t), toAbs(ny1 + (ny2 - ny1) * t));
      vTaskDelay(pdMS_TO_TICKS(stepDelay));
    }
    return sendPen(0x00, toAbs(nx2), toAbs(ny2));
  }

  // 兼容滚轮接口：自动转为垂直滑动手势（delta < 0 向下翻页/上滑，delta > 0 向上翻页/下滑）
  bool scrollWheel(int delta) {
    if (delta < 0) return swipeNormalized(0.50f, 0.72f, 0.50f, 0.28f, 200);
    return swipeNormalized(0.50f, 0.28f, 0.50f, 0.72f, 200);
  }

  // 发送 16-bit Consumer Control 媒体/系统按键
  bool sendConsumer(uint16_t usage) {
    if (!isReady()) return false;
    uint8_t rep[2] = {(uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8)};
    bool ok1 = sendReport(3, rep, sizeof(rep));
    vTaskDelay(pdMS_TO_TICKS(35));
    uint8_t zero[2] = {0, 0};
    bool ok2 = sendReport(3, zero, sizeof(zero));
    return ok1 && ok2;
  }

  bool sendHome()   { return sendKey(0x28, 0x08); } // Meta + Enter = Android Home
  bool sendBack()   { return sendKey(0x29, 0x00); } // Esc = Android Back
  bool sendRecent() { return sendKey(0x2B, 0x04); } // Alt + Tab = 多任务

  bool sendKey(uint8_t keycode, uint8_t modifier = 0) {
    if (!isReady()) return false;
    uint8_t rep[8] = {modifier, 0, keycode, 0, 0, 0, 0, 0};
    bool ok1 = sendReport(2, rep, sizeof(rep));
    vTaskDelay(pdMS_TO_TICKS(22));
    uint8_t zero[8] = {0};
    bool ok2 = sendReport(2, zero, sizeof(zero));
    vTaskDelay(pdMS_TO_TICKS(12));
    return ok1 && ok2;
  }

  bool typeAscii(const std::string& text) {
    if (!isReady()) return false;
    bool allOk = true;
    for (char c : text) {
      uint8_t mod = 0, code = 0;
      if (c >= 'a' && c <= 'z') code = 0x04 + (c - 'a');
      else if (c >= 'A' && c <= 'Z') { mod = 0x02; code = 0x04 + (c - 'A'); }
      else if (c >= '1' && c <= '9') code = 0x1E + (c - '1');
      else if (c == '0') code = 0x27;
      else if (c == ' ') code = 0x2C;
      else if (c == '\n') code = 0x28;
      else if (c == '.') code = 0x37;
      else if (c == '-') code = 0x2D;
      else if (c == '/') code = 0x38;
      if (code != 0) allOk = sendKey(code, mod) && allOk;
    }
    return allOk;
  }

 private:
  static constexpr int MAX_SUBS = 8;
  static inline OmniBleHid* inst_ = nullptr;
  static inline esp_hidd_dev_t* hidDev_ = nullptr;
  std::string devName_ = OMNI_BLE_NAME;
  static inline uint16_t connHandle_ = BLE_HS_CONN_HANDLE_NONE;
  static inline uint8_t ownAddrType_ = BLE_OWN_ADDR_PUBLIC;
  static inline uint8_t protoMode_ = ESP_HID_PROTOCOL_MODE_REPORT;
  static inline uint16_t subHandles_[MAX_SUBS] = {};
  static inline int subCount_ = 0;
  static inline uint32_t txOk_ = 0, txFail_ = 0;
  static inline int lastTxStatus_ = 0;
  static inline uint16_t lastTxHandle_ = 0;

  bool isReady() const {
    return connected && hidDev_ != nullptr && connHandle_ != BLE_HS_CONN_HANDLE_NONE && esp_hidd_dev_connected(hidDev_);
  }

  static uint16_t toAbs(float norm) {
    float clamped = std::max(0.0f, std::min(1.0f, norm));
    return (uint16_t)(clamped * 32767.0f);
  }

  bool sendPen(uint8_t flags, uint16_t x, uint16_t y) {
    uint8_t rep[5] = {flags, (uint8_t)(x & 0xFF), (uint8_t)(x >> 8), (uint8_t)(y & 0xFF), (uint8_t)(y >> 8)};
    return sendReport(1, rep, sizeof(rep));
  }

  bool sendReport(uint8_t reportId, const uint8_t* data, size_t len) {
    if (!isReady()) {
      lastNotifyRc = -1;
      return false;
    }
    for (int attempt = 0; attempt < 3; attempt++) {
      esp_err_t rc = esp_hidd_dev_input_set(hidDev_, 0, reportId, (uint8_t*)data, len);
      lastNotifyRc = (int)rc;
      if (rc == ESP_OK) {
        txOk_++;
        return true;
      }
      vTaskDelay(pdMS_TO_TICKS(5));
    }
    txFail_++;
    ESP_LOGW("BLE_HID", "esp_hidd_dev_input_set id=%u len=%u failed rc=%d", (unsigned)reportId, (unsigned)len, lastNotifyRc);
    return false;
  }

  static void trackSub(uint16_t h, bool on) {
    for (int i = 0; i < subCount_; i++) {
      if (subHandles_[i] == h) {
        if (!on) {
          for (int j = i + 1; j < subCount_; j++) subHandles_[j - 1] = subHandles_[j];
          subCount_--;
        }
        return;
      }
    }
    if (on && subCount_ < MAX_SUBS) subHandles_[subCount_++] = h;
  }

  static void startAdv() {
    if (ble_gap_adv_active()) return;
    struct ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.appearance = 0x03C2;
    fields.appearance_is_present = 1;
    static const ble_uuid16_t hidUuid = BLE_UUID16_INIT(0x1812);
    fields.uuids16 = &hidUuid;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;
    const char* name = inst_ ? inst_->devName_.c_str() : OMNI_BLE_NAME;
    fields.name = (const uint8_t*)name;
    fields.name_len = strlen(name);
    fields.name_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0) {
      ESP_LOGW("BLE_HID", "ble_gap_adv_set_fields rc=%d", rc);
      return;
    }

    struct ble_gap_adv_params advParams = {};
    advParams.conn_mode = BLE_GAP_CONN_MODE_UND;
    advParams.disc_mode = BLE_GAP_DISC_MODE_GEN;
    advParams.itvl_min = BLE_GAP_ADV_ITVL_MS(40);
    advParams.itvl_max = BLE_GAP_ADV_ITVL_MS(60);
    rc = ble_gap_adv_start(ownAddrType_, nullptr, BLE_HS_FOREVER, &advParams, gapEventCb, nullptr);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
      ESP_LOGW("BLE_HID", "ble_gap_adv_start rc=%d", rc);
    }
  }

  static void hiddEventCb(void* handler_args, esp_event_base_t base, int32_t id, void* event_data) {
    (void)handler_args; (void)base;
    auto ev = (esp_hidd_event_t)id;
    auto* param = (esp_hidd_event_data_t*)event_data;
    switch (ev) {
      case ESP_HIDD_START_EVENT:
        ble_hs_id_infer_auto(0, &ownAddrType_);
        ESP_LOGI("BLE_HID", "esp_hid START (addr_type=%u)", (unsigned)ownAddrType_);
        startAdv();
        break;
      case ESP_HIDD_CONNECT_EVENT:
        if (inst_) inst_->connected = true;
        ESP_LOGI("BLE_HID", "esp_hid CONNECT");
        break;
      case ESP_HIDD_PROTOCOL_MODE_EVENT:
        protoMode_ = param->protocol_mode.protocol_mode;
        ESP_LOGI("BLE_HID", "esp_hid PROTOCOL_MODE=%u", (unsigned)protoMode_);
        break;
      case ESP_HIDD_DISCONNECT_EVENT:
        if (inst_) inst_->connected = false;
        connHandle_ = BLE_HS_CONN_HANDLE_NONE;
        subCount_ = 0;
        ESP_LOGI("BLE_HID", "esp_hid DISCONNECT reason=%d", param->disconnect.reason);
        startAdv();
        break;
      default:
        break;
    }
  }

  static int gapEventCb(struct ble_gap_event* ev, void* arg) {
    (void)arg;
    switch (ev->type) {
      case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status == 0) {
          connHandle_ = ev->connect.conn_handle;
          if (inst_) inst_->connected = true;
          ESP_LOGI("BLE_HID", "GAP CONNECT handle=%u", (unsigned)connHandle_);
        } else {
          startAdv();
        }
        return 0;

      case BLE_GAP_EVENT_DISCONNECT:
        connHandle_ = BLE_HS_CONN_HANDLE_NONE;
        subCount_ = 0;
        if (inst_) inst_->connected = false;
        ESP_LOGI("BLE_HID", "GAP DISCONNECT reason=%d", ev->disconnect.reason);
        startAdv();
        return 0;

      case BLE_GAP_EVENT_ENC_CHANGE: {
        ESP_LOGI("BLE_HID", "GAP ENC_CHANGE status=%d", ev->enc_change.status);
        if (ev->enc_change.status == 0) {
          if (hidDev_) esp_hidd_dev_battery_set(hidDev_, 100);
          // 协商 15-22.5ms 低延迟连接间隔，确保滑动流畅跟手
          struct ble_gap_upd_params upd = {};
          upd.itvl_min = 12;
          upd.itvl_max = 18;
          upd.latency = 0;
          upd.supervision_timeout = 400;
          ble_gap_update_params(ev->enc_change.conn_handle, &upd);
        }
        return 0;
      }

      case BLE_GAP_EVENT_REPEAT_PAIRING: {
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &desc) == 0) {
          ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;
      }

      case BLE_GAP_EVENT_SUBSCRIBE:
        trackSub(ev->subscribe.attr_handle, ev->subscribe.cur_notify != 0);
        ESP_LOGI("BLE_HID", "GAP SUBSCRIBE attr=%u cur_notify=%d (sub_cnt=%d)",
                 (unsigned)ev->subscribe.attr_handle, (int)ev->subscribe.cur_notify, subCount_);
        return 0;

      case BLE_GAP_EVENT_NOTIFY_TX:
        lastTxStatus_ = ev->notify_tx.status;
        lastTxHandle_ = ev->notify_tx.attr_handle;
        return 0;

      case BLE_GAP_EVENT_ADV_COMPLETE:
        startAdv();
        return 0;

      default:
        return 0;
    }
  }

  static void hostTask(void* param) {
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
  }
};
