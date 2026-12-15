#pragma once
/**
 * ble_hid.h — NimBLE-Arduino 2.5.1 BLE HID 复合外设（标准键盘 + 媒体键 + 绝对坐标触控笔）
 *
 * Report ID 1: 标准 USB HID 键盘 (8 bytes)
 * Report ID 2: 消费者媒体控制键 (2 bytes: Home/Vol+/Vol-/Play/Mute)
 * Report ID 3: 绝对坐标数字化触控笔 (5 bytes: tip+inRange, x:0..32767, y:0..32767)
 */

#include <Arduino.h>
#include <NimBLEDevice.h>
#include <NimBLEHIDDevice.h>
#include "hw_config.h"

static const uint8_t OMNI_HID_REPORT_MAP[] = {
  // ---- Report ID 1: Keyboard ----
  0x05, 0x01,       // Usage Page (Generic Desktop)
  0x09, 0x06,       // Usage (Keyboard)
  0xA1, 0x01,       // Collection (Application)
  0x85, 0x01,       //   Report ID (1)
  0x05, 0x07,       //   Usage Page (Keyboard/Keypad)
  0x19, 0xE0, 0x29, 0xE7,
  0x15, 0x00, 0x25, 0x01,
  0x75, 0x01, 0x95, 0x08, 0x81, 0x02, // Modifiers (1B)
  0x95, 0x01, 0x75, 0x08, 0x81, 0x01, // Reserved (1B)
  0x95, 0x06, 0x75, 0x08,
  0x15, 0x00, 0x25, 0x65,
  0x05, 0x07, 0x19, 0x00, 0x29, 0x65,
  0x81, 0x00,                         // Key array (6B)
  0xC0,

  // ---- Report ID 2: Consumer Control (Home / Media / Volume) ----
  0x05, 0x0C,       // Usage Page (Consumer)
  0x09, 0x01,       // Usage (Consumer Control)
  0xA1, 0x01,       // Collection (Application)
  0x85, 0x02,       //   Report ID (2)
  0x19, 0x00, 0x2A, 0xFF, 0x02,
  0x15, 0x00, 0x26, 0xFF, 0x02,
  0x95, 0x01, 0x75, 0x10, 0x81, 0x00, // 16-bit consumer usage
  0xC0,

  // ---- Report ID 3: Absolute Digital Pen (0..32767) ----
  0x05, 0x0D,       // Usage Page (Digitizer)
  0x09, 0x02,       // Usage (Pen)
  0xA1, 0x01,       // Collection (Application)
  0x85, 0x03,       //   Report ID (3)
  0x09, 0x20,       //   Usage (Stylus)
  0xA1, 0x00,       //   Collection (Physical)
  0x09, 0x42,       //     Usage (Tip Switch)
  0x09, 0x32,       //     Usage (In Range)
  0x15, 0x00, 0x25, 0x01,
  0x75, 0x01, 0x95, 0x02, 0x81, 0x02,
  0x75, 0x06, 0x95, 0x01, 0x81, 0x03, // Padding 6 bits
  0x05, 0x01,       //     Usage Page (Generic Desktop)
  0x09, 0x30,       //     Usage (X)
  0x09, 0x31,       //     Usage (Y)
  0x15, 0x00, 0x26, 0xFF, 0x7F, // 0..32767
  0x75, 0x10, 0x95, 0x02, 0x81, 0x02,
  0xC0,
  0xC0
};

class OmniBleHid : public NimBLEServerCallbacks {
 public:
  bool enabled = false;
  bool connected = false;

  void begin(const char* devName = OMNI_BLE_NAME) {
    if (enabled) return;
    NimBLEDevice::init(devName);
    NimBLEDevice::setSecurityAuth(true, false, true);

    server_ = NimBLEDevice::createServer();
    server_->setCallbacks(this);

    hid_ = new NimBLEHIDDevice(server_);
    kbdIn_ = hid_->getInputReport(1);
    mediaIn_ = hid_->getInputReport(2);
    penIn_ = hid_->getInputReport(3);

    hid_->setManufacturer("ESP32-Omni");
    hid_->setPnp(0x02, 0x05AC, 0x820A, 0x0100);
    hid_->setHidInfo(0x00, 0x01);
    hid_->setReportMap((uint8_t*)OMNI_HID_REPORT_MAP, sizeof(OMNI_HID_REPORT_MAP));
    hid_->setBatteryLevel(100);

    server_->start();

    NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
    adv->setAppearance(HID_DIGITAL_PEN);
    adv->addServiceUUID(hid_->getHidService()->getUUID());
    adv->enableScanResponse(true);
    adv->start();
    enabled = true;
  }

  void onConnect(NimBLEServer* /*pServer*/, NimBLEConnInfo& /*connInfo*/) override {
    connected = true;
  }

  void onDisconnect(NimBLEServer* /*pServer*/, NimBLEConnInfo& /*connInfo*/, int /*reason*/) override {
    connected = false;
    NimBLEDevice::startAdvertising();
  }

  // 发送绝对坐标点击（normX/normY 为 0.0..1.0 归一化屏幕比例）
  bool tapNormalized(float normX, float normY, int holdMs = 35) {
    if (!connected || !penIn_) return false;
    uint16_t ax = (uint16_t)(constrain(normX, 0.0f, 1.0f) * 32767.0f);
    uint16_t ay = (uint16_t)(constrain(normY, 0.0f, 1.0f) * 32767.0f);
    sendPen(0x03, ax, ay); // Tip + InRange
    delay(constrain(holdMs, 10, 500));
    sendPen(0x02, ax, ay); // Up (InRange)
    delay(10);
    sendPen(0x00, ax, ay); // Out of range
    return true;
  }

  // 发送消费者控制键（如 home=0x0223, back=0x0224, vol_up=0x00E9, vol_down=0x00EA, play=0x00CD）
  bool sendConsumer(uint16_t usage) {
    if (!connected || !mediaIn_) return false;
    uint8_t rep[2] = {(uint8_t)(usage & 0xFF), (uint8_t)(usage >> 8)};
    mediaIn_->setValue(rep, 2);
    mediaIn_->notify();
    delay(30);
    uint8_t zero[2] = {0, 0};
    mediaIn_->setValue(zero, 2);
    mediaIn_->notify();
    return true;
  }

  // 发送单个 HID 键盘按键（含修饰键）
  bool sendKey(uint8_t keycode, uint8_t modifier = 0) {
    if (!connected || !kbdIn_) return false;
    uint8_t rep[8] = {modifier, 0, keycode, 0, 0, 0, 0, 0};
    kbdIn_->setValue(rep, 8);
    kbdIn_->notify();
    delay(20);
    uint8_t zero[8] = {0};
    kbdIn_->setValue(zero, 8);
    kbdIn_->notify();
    delay(12);
    return true;
  }

  // 输入 ASCII 文本（字母/数字/空格/回车）
  bool typeAscii(const String& text) {
    if (!connected || !kbdIn_) return false;
    for (size_t i = 0; i < text.length(); i++) {
      char c = text[i];
      uint8_t mod = 0, code = 0;
      if (c >= 'a' && c <= 'z') { code = 0x04 + (c - 'a'); }
      else if (c >= 'A' && c <= 'Z') { mod = 0x02; code = 0x04 + (c - 'A'); }
      else if (c >= '1' && c <= '9') { code = 0x1E + (c - '1'); }
      else if (c == '0') { code = 0x27; }
      else if (c == ' ') { code = 0x2C; }
      else if (c == '\n') { code = 0x28; }
      else if (c == '.') { code = 0x37; }
      else if (c == '-') { code = 0x2D; }
      else if (c == '/') { code = 0x38; }
      if (code != 0) sendKey(code, mod);
    }
    return true;
  }

 private:
  NimBLEServer* server_ = nullptr;
  NimBLEHIDDevice* hid_ = nullptr;
  NimBLECharacteristic* kbdIn_ = nullptr;
  NimBLECharacteristic* mediaIn_ = nullptr;
  NimBLECharacteristic* penIn_ = nullptr;

  void sendPen(uint8_t flags, uint16_t x, uint16_t y) {
    uint8_t rep[5] = {flags, (uint8_t)(x & 0xFF), (uint8_t)(x >> 8), (uint8_t)(y & 0xFF), (uint8_t)(y >> 8)};
    penIn_->setValue(rep, 5);
    penIn_->notify();
  }
};
