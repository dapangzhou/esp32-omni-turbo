#pragma once
/**
 * ble_hid.h — 纯 ESP-IDF NimBLE 复合 BLE HID 外设（键盘 + 媒体键 + 绝对坐标触控笔）
 */

#include <stdint.h>
#include <string.h>
#include <algorithm>
#include <string>
#include "esp_log.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "hw_config.h"

static const uint8_t OMNI_IDF_HID_REPORT_MAP[] = {
  // Report ID 1: Keyboard (8 bytes)
  0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, 0x01,
  0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02,
  0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
  0x95, 0x06, 0x75, 0x08, 0x15, 0x00, 0x25, 0x65, 0x05, 0x07, 0x19, 0x00, 0x29, 0x65, 0x81, 0x00,
  0xC0,
  // Report ID 2: Consumer Control (2 bytes)
  0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, 0x02,
  0x19, 0x00, 0x2A, 0xFF, 0x02, 0x15, 0x00, 0x26, 0xFF, 0x02, 0x95, 0x01, 0x75, 0x10, 0x81, 0x00,
  0xC0,
  // Report ID 3: Absolute Digital Pen (5 bytes)
  0x05, 0x0D, 0x09, 0x02, 0xA1, 0x01, 0x85, 0x03,
  0x09, 0x20, 0xA1, 0x00,
  0x09, 0x42, 0x09, 0x32, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
  0x75, 0x06, 0x95, 0x01, 0x81, 0x03,
  0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x00, 0x26, 0xFF, 0x7F, 0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
  0xC0, 0xC0
};

class OmniBleHid {
 public:
  bool enabled = false;
  bool connected = false;

  void begin(const char* devName = OMNI_BLE_NAME) {
    if (enabled) return;
    devName_ = devName;
    inst_ = this;

    if (nimble_port_init() != ESP_OK) {
      ESP_LOGW("BLE_HID", "nimble_port_init failed");
      return;
    }

    ble_hs_cfg.reset_cb = onReset;
    ble_hs_cfg.sync_cb = onSync;
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_name_set(devName_.c_str());
    ble_svc_gap_device_appearance_set(0x03C2); // HID Digital Pen / Mouse

    ble_gatts_count_cfg(gattSvcs_);
    ble_gatts_add_svcs(gattSvcs_);

    nimble_port_freertos_init(hostTask);
    enabled = true;
  }

  bool tapNormalized(float normX, float normY, int holdMs = 35) {
    if (!connected || connHandle_ == BLE_HS_CONN_HANDLE_NONE) return false;
    uint16_t ax = (uint16_t)(std::max(0.0f, std::min(1.0f, normX)) * 32767.0f);
    uint16_t ay = (uint16_t)(std::max(0.0f, std::min(1.0f, normY)) * 32767.0f);
    sendPen(0x03, ax, ay);
    vTaskDelay(pdMS_TO_TICKS(std::max(10, std::min(500, holdMs))));
    sendPen(0x02, ax, ay);
    vTaskDelay(pdMS_TO_TICKS(10));
    sendPen(0x00, ax, ay);
    return true;
  }

  bool sendConsumer(uint16_t usage) {
    if (!connected || connHandle_ == BLE_HS_CONN_HANDLE_NONE) return false;
    uint8_t rep[2] = {(uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8)};
    notifyVal(hMedia_, rep, 2);
    vTaskDelay(pdMS_TO_TICKS(30));
    uint8_t zero[2] = {0, 0};
    notifyVal(hMedia_, zero, 2);
    return true;
  }

  bool sendKey(uint8_t keycode, uint8_t modifier = 0) {
    if (!connected || connHandle_ == BLE_HS_CONN_HANDLE_NONE) return false;
    uint8_t rep[8] = {modifier, 0, keycode, 0, 0, 0, 0, 0};
    notifyVal(hKbd_, rep, 8);
    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t zero[8] = {0};
    notifyVal(hKbd_, zero, 8);
    vTaskDelay(pdMS_TO_TICKS(12));
    return true;
  }

  bool typeAscii(const std::string& text) {
    if (!connected) return false;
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
      if (code != 0) sendKey(code, mod);
    }
    return true;
  }

 private:
  static inline OmniBleHid* inst_ = nullptr;
  std::string devName_ = OMNI_BLE_NAME;
  static inline uint16_t connHandle_ = BLE_HS_CONN_HANDLE_NONE;
  static inline uint8_t ownAddrType_ = 0;
  static inline uint16_t hKbd_ = 0, hMedia_ = 0, hPen_ = 0;
  static inline uint8_t protoMode_ = 1; // Report protocol

  void sendPen(uint8_t flags, uint16_t x, uint16_t y) {
    uint8_t rep[5] = {flags, (uint8_t)(x & 0xFF), (uint8_t)(x >> 8), (uint8_t)(y & 0xFF), (uint8_t)(y >> 8)};
    notifyVal(hPen_, rep, 5);
  }

  void notifyVal(uint16_t attrHandle, const uint8_t* data, size_t len) {
    if (connHandle_ == BLE_HS_CONN_HANDLE_NONE || attrHandle == 0) return;
    struct os_mbuf* om = ble_hs_mbuf_from_flat(data, len);
    if (om) ble_gatts_notify_custom(connHandle_, attrHandle, om);
  }

  static int hidAccessCb(uint16_t conn_handle, uint16_t attr_handle, struct ble_gatt_access_ctxt* ctxt, void* arg) {
    uintptr_t tag = (uintptr_t)arg;
    if (tag == 1) { // HID Info: bcdHID 1.11, country 0, flags 0x02 (normally connectable)
      static const uint8_t info[4] = {0x11, 0x01, 0x00, 0x02};
      return os_mbuf_append(ctxt->om, info, sizeof(info)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    } else if (tag == 2) { // Report Map
      return os_mbuf_append(ctxt->om, OMNI_IDF_HID_REPORT_MAP, sizeof(OMNI_IDF_HID_REPORT_MAP)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    } else if (tag == 3) { // Protocol Mode
      if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        if (OS_MBUF_PKTLEN(ctxt->om) >= 1) ble_hs_mbuf_to_flat(ctxt->om, &protoMode_, 1, nullptr);
        return 0;
      }
      return os_mbuf_append(ctxt->om, &protoMode_, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    } else if (tag == 4) { // Control Point
      return 0;
    } else if (tag == 10 || tag == 11 || tag == 12) { // Input report read -> zeros
      uint8_t z[8] = {0};
      size_t sz = (tag == 10) ? 8 : ((tag == 11) ? 2 : 5);
      return os_mbuf_append(ctxt->om, z, sz) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    } else if (tag == 20 || tag == 21 || tag == 22) { // Report Reference Descriptor (ID, Type=1 Input)
      uint8_t ref[2] = {(uint8_t)(tag - 19), 0x01};
      return os_mbuf_append(ctxt->om, ref, 2) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    } else if (tag == 30) { // Battery Level 100%
      uint8_t bat = 100;
      return os_mbuf_append(ctxt->om, &bat, 1) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    } else if (tag == 31) { // PnP ID
      static const uint8_t pnp[7] = {0x02, 0xAC, 0x05, 0x0A, 0x82, 0x00, 0x01};
      return os_mbuf_append(ctxt->om, pnp, sizeof(pnp)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return 0;
  }

  static void startAdv() {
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
    ble_gap_adv_set_fields(&fields);

    struct ble_gap_adv_params advParams = {};
    advParams.conn_mode = BLE_GAP_CONN_MODE_UND;
    advParams.disc_mode = BLE_GAP_DISC_MODE_GEN;
    // 250ms..400ms 广播间隔（单位 0.625ms）：既保证手机快速发现，又不与 2.4GHz Wi-Fi 抢天线
    advParams.itvl_min = 400;
    advParams.itvl_max = 640;
    ble_gap_adv_start(ownAddrType_, nullptr, BLE_HS_FOREVER, &advParams, gapEventCb, nullptr);
  }

  static int gapEventCb(struct ble_gap_event* ev, void* arg) {
    (void)arg;
    if (ev->type == BLE_GAP_EVENT_CONNECT) {
      if (ev->connect.status == 0) {
        connHandle_ = ev->connect.conn_handle;
        if (inst_) inst_->connected = true;
      } else {
        startAdv();
      }
    } else if (ev->type == BLE_GAP_EVENT_DISCONNECT) {
      connHandle_ = BLE_HS_CONN_HANDLE_NONE;
      if (inst_) inst_->connected = false;
      startAdv();
    } else if (ev->type == BLE_GAP_EVENT_ADV_COMPLETE) {
      startAdv();
    }
    return 0;
  }

  static void onReset(int reason) { (void)reason; }
  static void onSync() {
    ble_hs_id_infer_auto(0, &ownAddrType_);
    startAdv();
  }
  static void hostTask(void* param) {
    (void)param;
    nimble_port_run();
    nimble_port_freertos_deinit();
  }

  static inline const ble_uuid16_t uHidSvc_   = BLE_UUID16_INIT(0x1812);
  static inline const ble_uuid16_t uHidInfo_  = BLE_UUID16_INIT(0x2A4A);
  static inline const ble_uuid16_t uRepMap_   = BLE_UUID16_INIT(0x2A4B);
  static inline const ble_uuid16_t uCtrlPt_   = BLE_UUID16_INIT(0x2A4C);
  static inline const ble_uuid16_t uReport_   = BLE_UUID16_INIT(0x2A4D);
  static inline const ble_uuid16_t uProto_    = BLE_UUID16_INIT(0x2A4E);
  static inline const ble_uuid16_t uRepRef_   = BLE_UUID16_INIT(0x2908);
  static inline const ble_uuid16_t uBatSvc_   = BLE_UUID16_INIT(0x180F);
  static inline const ble_uuid16_t uBatLvl_   = BLE_UUID16_INIT(0x2A19);
  static inline const ble_uuid16_t uDisSvc_   = BLE_UUID16_INIT(0x180A);
  static inline const ble_uuid16_t uPnpId_    = BLE_UUID16_INIT(0x2A50);

  static inline struct ble_gatt_dsc_def dscKbd_[2] = {
    { &uRepRef_.u, BLE_ATT_F_READ, 0, hidAccessCb, (void*)20 }, { 0 }
  };
  static inline struct ble_gatt_dsc_def dscMedia_[2] = {
    { &uRepRef_.u, BLE_ATT_F_READ, 0, hidAccessCb, (void*)21 }, { 0 }
  };
  static inline struct ble_gatt_dsc_def dscPen_[2] = {
    { &uRepRef_.u, BLE_ATT_F_READ, 0, hidAccessCb, (void*)22 }, { 0 }
  };

  static inline struct ble_gatt_chr_def hidChrs_[8] = {
    { &uHidInfo_.u, hidAccessCb, (void*)1, nullptr, BLE_GATT_CHR_F_READ, 0, nullptr, nullptr },
    { &uRepMap_.u,  hidAccessCb, (void*)2, nullptr, BLE_GATT_CHR_F_READ, 0, nullptr, nullptr },
    { &uProto_.u,   hidAccessCb, (void*)3, nullptr, BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE_NO_RSP, 0, nullptr, nullptr },
    { &uCtrlPt_.u,  hidAccessCb, (void*)4, nullptr, BLE_GATT_CHR_F_WRITE_NO_RSP, 0, nullptr, nullptr },
    { &uReport_.u,  hidAccessCb, (void*)10, dscKbd_,   BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, 0, &hKbd_, nullptr },
    { &uReport_.u,  hidAccessCb, (void*)11, dscMedia_, BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, 0, &hMedia_, nullptr },
    { &uReport_.u,  hidAccessCb, (void*)12, dscPen_,   BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY, 0, &hPen_, nullptr },
    { 0 }
  };

  static inline struct ble_gatt_chr_def batChrs_[2] = {
    { &uBatLvl_.u, hidAccessCb, (void*)30, nullptr, BLE_GATT_CHR_F_READ, 0, nullptr, nullptr }, { 0 }
  };
  static inline struct ble_gatt_chr_def disChrs_[2] = {
    { &uPnpId_.u, hidAccessCb, (void*)31, nullptr, BLE_GATT_CHR_F_READ, 0, nullptr, nullptr }, { 0 }
  };

  static inline struct ble_gatt_svc_def gattSvcs_[4] = {
    { BLE_GATT_SVC_TYPE_PRIMARY, &uHidSvc_.u, nullptr, hidChrs_ },
    { BLE_GATT_SVC_TYPE_PRIMARY, &uBatSvc_.u, nullptr, batChrs_ },
    { BLE_GATT_SVC_TYPE_PRIMARY, &uDisSvc_.u, nullptr, disChrs_ },
    { 0 }
  };
};
