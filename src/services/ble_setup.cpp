#include "services/ble_setup.h"

#if PLANE_RADAR_BLE_SETUP

#include <Arduino.h>
#include <ArduinoJson.h>
#include <NimBLEDevice.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "services/radar_location.h"
#include "ui/radar_range.h"

namespace services::ble_setup {

namespace {

constexpr unsigned long kConnectTimeoutMs = 20000;
constexpr unsigned long kRetryDelayMs = 1000;
constexpr int kMaxConnectAttempts = 3;
/** Keep BLE up this long after "connected"/"saved" so the notify gets out. */
constexpr unsigned long kTeardownDelayMs = 2500;
constexpr size_t kMaxNetworks = 30;
constexpr size_t kPageBudget = 460;
constexpr size_t kMaxConfigBytes = 600;

enum class State : uint8_t { kIdle, kConnecting, kDoneWait };

char s_name[20] = "";
Mode s_mode = Mode::kWifiSetup;
bool s_active = false;
NimBLEServer* s_server = nullptr;
NimBLECharacteristic* s_scan_chr = nullptr;
NimBLECharacteristic* s_status_chr = nullptr;
SemaphoreHandle_t s_lock = nullptr;

// Shared between the NimBLE host task (callbacks) and loop(); guarded by s_lock.
std::vector<std::string> s_pages;
size_t s_scan_count = 0;
std::string s_cfg_rx;
std::string s_cfg_msg;
bool s_cfg_ready = false;
volatile bool s_scan_requested = false;

bool s_scanning = false;
State s_state = State::kIdle;
unsigned long s_state_ms = 0;
Event s_done_event = Event::kNone;
String s_ssid;
String s_pass;
int s_attempts = 0;
bool s_retry_pending = false;
unsigned long s_retry_at_ms = 0;
uint32_t s_seen_fail_events = 0;
volatile uint32_t s_fail_events = 0;
volatile uint8_t s_last_reason = 0;
wifi_event_id_t s_event_id = 0;

void lock() { xSemaphoreTake(s_lock, portMAX_DELAY); }
void unlock() { xSemaphoreGive(s_lock); }

std::string attValue(NimBLECharacteristic* c) {
  NimBLEAttValue v = c->getValue();
  return std::string(reinterpret_cast<const char*>(v.data()), v.length());
}

void setStatus(const char* st, const char* why = "", const char* ip = "") {
  if (!s_active || s_status_chr == nullptr) {
    return;
  }
  JsonDocument doc;
  doc["st"] = st;
  if (why[0] != '\0') doc["why"] = why;
  if (ip[0] != '\0') doc["ip"] = ip;
  doc["mode"] = s_mode == Mode::kWifiSetup ? "setup" : "location";
  doc["name"] = s_name;
  doc["lat"] = services::location::lat();
  doc["lon"] = services::location::lon();
  doc["miles"] = ui::radar::useMiles();
  doc["runways"] = ui::radar::showRunways();
  lock();
  doc["scan"] = s_scan_count;
  doc["pages"] = s_pages.size();
  unlock();
  std::string out;
  serializeJson(doc, out);
  s_status_chr->setValue(out);
  s_status_chr->notify();
  Serial.printf("BLE setup: status %s\n", out.c_str());
}

void selectPage(size_t page) {
  lock();
  if (page < s_pages.size()) {
    s_scan_chr->setValue(s_pages[page]);
  }
  unlock();
}

class ScanCallbacks : public NimBLECharacteristicCallbacks {
 public:
  using NimBLECharacteristicCallbacks::onWrite;
  void onWrite(NimBLECharacteristic* c) override {
    const std::string v = attValue(c);
    if (v.rfind("scan", 0) == 0) {
      s_scan_requested = true;
      return;
    }
    const size_t pos = v.find("\"p\"");
    const char* digits = v.c_str();
    if (pos != std::string::npos) {
      const size_t colon = v.find(':', pos);
      digits = colon != std::string::npos ? v.c_str() + colon + 1 : "";
    }
    selectPage(static_cast<size_t>(strtoul(digits, nullptr, 10)));
  }
};

class ConfigCallbacks : public NimBLECharacteristicCallbacks {
 public:
  using NimBLECharacteristicCallbacks::onWrite;
  void onWrite(NimBLECharacteristic* c) override {
    const std::string v = attValue(c);
    if (v.empty()) {
      return;
    }
    lock();
    if (v[0] == '{') {  // unframed single write (e.g. from nRF Connect)
      s_cfg_msg = v;
      s_cfg_ready = true;
      s_cfg_rx.clear();
    } else {
      const uint8_t flags = static_cast<uint8_t>(v[0]);
      if (flags & 0x01) s_cfg_rx.clear();
      if (s_cfg_rx.size() + v.size() - 1 <= kMaxConfigBytes) {
        s_cfg_rx.append(v, 1, std::string::npos);
      }
      if (flags & 0x02) {
        s_cfg_msg = s_cfg_rx;
        s_cfg_ready = true;
        s_cfg_rx.clear();
      }
    }
    unlock();
  }
};

class ServerCallbacks : public NimBLEServerCallbacks {
 public:
  using NimBLEServerCallbacks::onConnect;
  using NimBLEServerCallbacks::onDisconnect;
  void onConnect(NimBLEServer*) override { Serial.println("BLE setup: phone connected"); }
  void onDisconnect(NimBLEServer*) override {
    Serial.println("BLE setup: phone disconnected");
  }
};

ScanCallbacks s_scan_cb;
ConfigCallbacks s_config_cb;
ServerCallbacks s_server_cb;

void onWifiDisconnected(arduino_event_id_t, arduino_event_info_t info) {
  const uint8_t reason = info.wifi_sta_disconnected.reason;
  if (reason == WIFI_REASON_ASSOC_LEAVE) {
    return;  // our own disconnect/re-begin, not a failure
  }
  s_last_reason = reason;
  s_fail_events = s_fail_events + 1;
}

const char* reasonText(uint8_t reason) {
  switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
      return "wrong_password";
    case WIFI_REASON_NO_AP_FOUND:
      return "ap_not_found";
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_ASSOC_EXPIRE:
      return "assoc_failed";
    case WIFI_REASON_BEACON_TIMEOUT:
      return "signal_lost";
    case 0:
      return "timeout";
    default:
      return "wifi_error";
  }
}

// --- Wi-Fi scan -------------------------------------------------------------

struct Network {
  String ssid;
  int32_t rssi;
  uint8_t auth;
};

void publishScan(int n) {
  std::vector<Network> nets;
  for (int i = 0; i < n; ++i) {
    const String ssid = WiFi.SSID(i);
    if (ssid.length() == 0) continue;
    const int32_t rssi = WiFi.RSSI(i);
    auto it = std::find_if(nets.begin(), nets.end(),
                           [&](const Network& x) { return x.ssid == ssid; });
    if (it != nets.end()) {
      if (rssi > it->rssi) it->rssi = rssi;
      continue;
    }
    nets.push_back({ssid, rssi, static_cast<uint8_t>(WiFi.encryptionType(i))});
  }
  WiFi.scanDelete();
  std::sort(nets.begin(), nets.end(),
            [](const Network& a, const Network& b) { return a.rssi > b.rssi; });
  if (nets.size() > kMaxNetworks) nets.resize(kMaxNetworks);

  // Split into pages that fit one characteristic value.
  std::vector<std::pair<size_t, size_t>> ranges;
  size_t start = 0;
  size_t used = 40;  // {"p":..,"of":..,"ap":[]} overhead
  for (size_t i = 0; i < nets.size(); ++i) {
    JsonDocument e;
    JsonArray a = e.to<JsonArray>();
    a.add(nets[i].ssid.c_str());
    a.add(nets[i].rssi);
    a.add(nets[i].auth);
    const size_t len = measureJson(e) + 1;
    if (i > start && used + len > kPageBudget) {
      ranges.push_back({start, i});
      start = i;
      used = 40;
    }
    used += len;
  }
  if (start < nets.size() || nets.empty()) ranges.push_back({start, nets.size()});

  std::vector<std::string> pages;
  for (size_t p = 0; p < ranges.size(); ++p) {
    JsonDocument doc;
    doc["p"] = p;
    doc["of"] = ranges.size();
    JsonArray ap = doc["ap"].to<JsonArray>();
    for (size_t i = ranges[p].first; i < ranges[p].second; ++i) {
      JsonArray a = ap.add<JsonArray>();
      a.add(nets[i].ssid.c_str());
      a.add(nets[i].rssi);
      a.add(nets[i].auth);
    }
    std::string out;
    serializeJson(doc, out);
    pages.push_back(out);
  }

  lock();
  s_pages.swap(pages);
  s_scan_count = nets.size();
  if (!s_pages.empty()) s_scan_chr->setValue(s_pages[0]);
  unlock();
  Serial.printf("BLE setup: scan found %u networks (%u pages)\n",
                static_cast<unsigned>(nets.size()), static_cast<unsigned>(ranges.size()));
  setStatus("scanned");
}

void pumpScan() {
  if (s_scan_requested && !s_scanning && s_state != State::kConnecting) {
    s_scan_requested = false;
    if (WiFi.scanNetworks(true /*async*/, false) == WIFI_SCAN_FAILED) {
      setStatus("failed", "scan_failed");
      return;
    }
    s_scanning = true;
    setStatus("scanning");
    return;
  }
  if (!s_scanning) {
    return;
  }
  const int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_RUNNING) {
    return;
  }
  s_scanning = false;
  if (n < 0) {
    WiFi.scanDelete();
    setStatus("failed", "scan_failed");
    return;
  }
  publishScan(n);
}

// --- Config + connect -----------------------------------------------------

void copyCoord(JsonVariantConst v, char* out, size_t len) {
  if (v.is<const char*>()) {
    snprintf(out, len, "%s", v.as<const char*>());
  } else {
    snprintf(out, len, "%.6f", v.as<double>());
  }
}

void startConnect() {
  s_attempts = 1;
  s_retry_pending = false;
  s_seen_fail_events = s_fail_events;
  s_last_reason = 0;
  setStatus("connecting");
  WiFi.setAutoReconnect(false);
  // Store the credentials in the ESP-IDF Wi-Fi NVS exactly like WiFiManager
  // does (persistent begin), so the normal boot path reconnects.
  WiFi.persistent(true);
  WiFi.begin(s_ssid.c_str(), s_pass.c_str());
  WiFi.persistent(false);
  s_state = State::kConnecting;
  s_state_ms = millis();
  Serial.printf("BLE setup: connecting to \"%s\"\n", s_ssid.c_str());
}

void failConnect(const char* why) {
  WiFi.disconnect(false, false);  // stop STA retries; keeps the setup AP + creds
  s_state = State::kIdle;
  s_pass = "";
  setStatus("failed", why);
}

void pumpConnect() {
  if (s_state != State::kConnecting) {
    return;
  }
  const unsigned long now = millis();
  if (WiFi.status() == WL_CONNECTED && WiFi.localIP() != IPAddress(0, 0, 0, 0)) {
    WiFi.setAutoReconnect(true);
    s_pass = "";
    const String ip = WiFi.localIP().toString();
    setStatus("connected", "", ip.c_str());
    s_state = State::kDoneWait;
    s_state_ms = now;
    s_done_event = Event::kWifiConnected;
    return;
  }
  if (s_fail_events != s_seen_fail_events) {
    s_seen_fail_events = s_fail_events;
    if (s_attempts >= kMaxConnectAttempts) {
      failConnect(reasonText(s_last_reason));
      return;
    }
    s_retry_pending = true;
    s_retry_at_ms = now + kRetryDelayMs;
  }
  if (s_retry_pending && static_cast<long>(now - s_retry_at_ms) >= 0) {
    s_retry_pending = false;
    ++s_attempts;
    WiFi.begin(s_ssid.c_str(), s_pass.c_str());
  }
  if (now - s_state_ms > kConnectTimeoutMs) {
    failConnect(reasonText(s_last_reason));
  }
}

void handleConfig(const std::string& msg) {
  JsonDocument doc;
  if (deserializeJson(doc, msg) != DeserializationError::Ok || !doc.is<JsonObject>()) {
    setStatus("failed", "bad_json");
    return;
  }
  if (s_state == State::kConnecting) {
    setStatus("failed", "busy");
    return;
  }
  if (!doc["lat"].isNull() && !doc["lon"].isNull()) {
    char lat[24];
    char lon[24];
    copyCoord(doc["lat"], lat, sizeof(lat));
    copyCoord(doc["lon"], lon, sizeof(lon));
    if (!services::location::saveFromStrings(lat, lon)) {
      setStatus("failed", "bad_location");
      return;
    }
  }
  if (doc["miles"].is<bool>()) {
    ui::radar::saveMilesFromPortal(doc["miles"].as<bool>() ? "T" : "");
  }
  if (doc["runways"].is<bool>()) {
    ui::radar::saveRunwaysFromPortal(doc["runways"].as<bool>() ? "T" : "");
  }

  const char* ssid = doc["ssid"] | "";
  if (s_mode == Mode::kWifiSetup && ssid[0] != '\0') {
    s_ssid = ssid;
    s_pass = doc["pass"] | "";
    startConnect();
    return;
  }
  setStatus("saved");
  if (s_mode == Mode::kLocationOnly) {
    s_state = State::kDoneWait;
    s_state_ms = millis();
    s_done_event = Event::kLocationSaved;
  }
}

}  // namespace

const char* deviceName() {
  if (s_name[0] == '\0') {
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_BT);
    snprintf(s_name, sizeof(s_name), "PlaneRadar-%02X%02X", mac[4], mac[5]);
  }
  return s_name;
}

bool active() { return s_active; }

bool begin(Mode mode) {
  s_mode = mode;
  if (s_active) {
    setStatus("idle");
    return true;
  }
  if (s_lock == nullptr) {
    s_lock = xSemaphoreCreateMutex();
  }
  deviceName();
  NimBLEDevice::init(s_name);
  NimBLEDevice::setPower(ESP_PWR_LVL_P9);
  NimBLEDevice::setMTU(247);

  s_server = NimBLEDevice::createServer();
  s_server->setCallbacks(&s_server_cb, false);
  NimBLEService* svc = s_server->createService(kServiceUuid);
  s_scan_chr = svc->createCharacteristic(
      kScanUuid, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::WRITE);
  NimBLECharacteristic* cfg = svc->createCharacteristic(
      kConfigUuid, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  s_status_chr = svc->createCharacteristic(
      kStatusUuid, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::NOTIFY);
  s_scan_chr->setCallbacks(&s_scan_cb);
  cfg->setCallbacks(&s_config_cb);
  s_scan_chr->setValue("{\"p\":0,\"of\":0,\"ap\":[]}");
  svc->start();

  // Service UUID in the advertisement, name in the scan response (both fit).
  NimBLEAdvertising* adv = NimBLEDevice::getAdvertising();
  NimBLEAdvertisementData ad;
  ad.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  ad.setCompleteServices(NimBLEUUID(kServiceUuid));
  NimBLEAdvertisementData sr;
  sr.setName(s_name);
  adv->setAdvertisementData(ad);
  adv->setScanResponseData(sr);
  adv->start();

  s_event_id = WiFi.onEvent(onWifiDisconnected, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  lock();
  s_pages.clear();
  s_scan_count = 0;
  s_cfg_ready = false;
  s_cfg_rx.clear();
  unlock();
  s_scan_requested = false;
  s_scanning = false;
  s_state = State::kIdle;
  s_active = true;
  setStatus("idle");
  Serial.printf("BLE setup: advertising as %s (%s mode)\n", s_name,
                mode == Mode::kWifiSetup ? "Wi-Fi setup" : "location");
  return true;
}

void end() {
  if (!s_active) {
    return;
  }
  s_active = false;
  WiFi.removeEvent(s_event_id);
  if (s_scanning) {
    WiFi.scanDelete();
    s_scanning = false;
  }
  NimBLEDevice::deinit(true);  // frees the host, server and controller heap
  s_server = nullptr;
  s_scan_chr = nullptr;
  s_status_chr = nullptr;
  lock();
  std::vector<std::string>().swap(s_pages);
  std::string().swap(s_cfg_rx);
  std::string().swap(s_cfg_msg);
  s_cfg_ready = false;
  unlock();
  s_pass = "";
  s_state = State::kIdle;
  Serial.printf("BLE setup: stopped (free heap %u B)\n",
                static_cast<unsigned>(ESP.getFreeHeap()));
}

Event loop() {
  if (!s_active) {
    return Event::kNone;
  }
  std::string msg;
  lock();
  if (s_cfg_ready) {
    msg.swap(s_cfg_msg);
    s_cfg_ready = false;
  }
  unlock();
  if (!msg.empty()) {
    handleConfig(msg);
  }
  pumpScan();
  pumpConnect();
  if (s_state == State::kDoneWait && millis() - s_state_ms >= kTeardownDelayMs) {
    s_state = State::kIdle;
    const Event e = s_done_event;
    s_done_event = Event::kNone;
    return e;
  }
  return Event::kNone;
}

}  // namespace services::ble_setup

#endif  // PLANE_RADAR_BLE_SETUP
