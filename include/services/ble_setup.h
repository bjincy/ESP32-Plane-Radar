#pragma once

#include <cstdint>

#include "config.h"

/**
 * BLE provisioning for the Web Bluetooth setup page (docs/setup/index.html).
 * Compiled only with PLANE_RADAR_BLE_SETUP (XIAO ESP32S3 env).
 *
 * GATT service kServiceUuid:
 *   SCAN   (read, write)  write "scan" to start a Wi-Fi scan; write {"p":N} (or "N")
 *                         to select a page; read returns the selected page:
 *                         {"p":0,"of":2,"ap":[["ssid",-52,3],...]} (<= ~480 bytes;
 *                         auth = wifi_auth_mode_t, 0 = open).
 *   CONFIG (write)        JSON {"ssid","pass","lat","lon","miles","runways"}; omit
 *                         "ssid" for a location-only update. Sent in chunks: byte 0
 *                         of each write is a flag byte (bit0 = first, bit1 = last),
 *                         the rest is payload. A single write starting with '{' is
 *                         also accepted as a complete message.
 *   STATUS (read, notify) JSON {"st":"idle|scanning|scanned|connecting|connected|
 *                         failed|saved","why":"...","ip":"...","mode":"setup|location",
 *                         "name","lat","lon","miles","runways","scan","pages"}.
 *                         Notifications may be truncated by a small MTU; the page
 *                         re-reads the characteristic on every notification.
 */
namespace services::ble_setup {

constexpr char kServiceUuid[] = "8a6a0001-4f5c-4b0e-9d6c-726164617221";
constexpr char kScanUuid[] = "8a6a0002-4f5c-4b0e-9d6c-726164617221";
constexpr char kConfigUuid[] = "8a6a0003-4f5c-4b0e-9d6c-726164617221";
constexpr char kStatusUuid[] = "8a6a0004-4f5c-4b0e-9d6c-726164617221";

enum class Mode : uint8_t { kWifiSetup, kLocationOnly };
enum class Event : uint8_t { kNone, kWifiConnected, kLocationSaved };

/** "PlaneRadar-XXXX" (last 4 hex digits of the BLE MAC). Valid before begin(). */
const char* deviceName();

/** Start advertising + GATT server. Safe to call when already active. */
bool begin(Mode mode);
/** Stop BLE and free the NimBLE host/controller memory. */
void end();
bool active();

/** Pump scans, config writes and the Wi-Fi connect attempt. Call often. */
Event loop();

}  // namespace services::ble_setup
