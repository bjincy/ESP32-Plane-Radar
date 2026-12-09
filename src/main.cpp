/**
 * Plane Radar — WiFi setup, then radar UI on the round GC9A01 display.
 */

#include <Arduino.h>
#include <WiFi.h>

#include "config.h"
#include "hardware/display.h"
#include "services/adsb_client.h"
#include "services/ble_setup.h"
#include "services/radar_location.h"
#include "services/wifi_setup.h"
#include "ui/radar_display.h"
#include "ui/radar_range.h"
#include "ui/status_screens.h"

namespace {

bool g_radar_visible = false;
unsigned long g_wifi_down_since = 0;
unsigned long g_last_reconnect_ms = 0;
unsigned long g_last_redraw_ms = 0;

void showRadarIfConnected() {
  if (WiFi.status() != WL_CONNECTED) {
    g_radar_visible = false;
    return;
  }
  ui::radarDisplayDraw();
  g_radar_visible = true;
}

void onRangeTap() {
  ui::radar::rangeNext();
  char range_label[12];
  ui::radar::formatCurrentRing3Label(range_label, sizeof(range_label));
  Serial.printf("Range: %s (outer ~%.0f km)\n", range_label,
                ui::radar::rangeCurrent().outer_km);

  if (g_radar_visible && WiFi.status() == WL_CONNECTED) {
    ui::radarDisplayDraw();
  }
}

#if PLANE_RADAR_ENHANCED_UI
// Single tap = next range (page switch on stats), double tap = cycle radar -> card -> stats. A first
// tap is held back until the double-tap window closes, so a double tap never
// also changes the range.
bool g_tap_pending = false;
unsigned long g_first_tap_ms = 0;

void onDoubleTap() {
  ui::radarDisplayCycleView();
  Serial.printf("View: %s\n", ui::radarDisplayViewName());
}

#if PLANE_RADAR_BLE_SETUP
// Location-only BLE setup while the radar is running (Wi-Fi untouched).
bool g_location_mode = false;
unsigned long g_location_mode_ms = 0;

void enterLocationSetup() {
  if (g_location_mode || !services::ble_setup::begin(
                             services::ble_setup::Mode::kLocationOnly)) {
    return;
  }
  g_location_mode = true;
  g_location_mode_ms = millis();
  g_tap_pending = false;
  statusScreenLocationSetup();
}

void exitLocationSetup(const char* why) {
  services::ble_setup::end();
  g_location_mode = false;
  g_radar_visible = false;  // loop() redraws the radar
  Serial.printf("Location setup ended (%s)\n", why);
}

/** Returns true while location mode owns the screen. */
bool pumpLocationSetup() {
  if (!g_location_mode) {
    return false;
  }
  if (bootButtonConsumeTap() || bootButtonConsumeLocationHold()) {
    exitLocationSetup("cancelled");
  } else if (services::ble_setup::loop() ==
             services::ble_setup::Event::kLocationSaved) {
    exitLocationSetup("location saved");
  } else if (millis() - g_location_mode_ms >= config::kLocationSetupTimeoutMs) {
    exitLocationSetup("timeout");
  }
  return g_location_mode;
}
#endif

void handleBootButton() {
  bootButtonPollLongPress();
  const unsigned long now = millis();
#if PLANE_RADAR_BLE_SETUP
  if (g_location_mode) {
    return;  // pumpLocationSetup() owns the button
  }
  if (bootButtonConsumeLocationHold()) {
    g_tap_pending = false;
    if (g_radar_visible && ui::radarDisplayHandleLongHold()) {
      return;  // all-time stats page: arm / confirm "reset all-time stats"
    }
    if (WiFi.status() == WL_CONNECTED) {
      enterLocationSetup();
    }
    return;
  }
#endif
  if (bootButtonConsumeTap()) {
    if (g_tap_pending && now - g_first_tap_ms <= config::kDoubleTapWindowMs) {
      g_tap_pending = false;
      if (g_radar_visible) {
        onDoubleTap();
      }
    } else {
      g_tap_pending = true;
      g_first_tap_ms = now;
    }
  }
  if (g_tap_pending && now - g_first_tap_ms > config::kDoubleTapWindowMs) {
    g_tap_pending = false;
    if (!ui::radarDisplayHandleTap()) {
      onRangeTap();
    }
  }
}
#else
void handleBootButton() {
  bootButtonPollLongPress();
  if (bootButtonConsumeTap()) {
    onRangeTap();
  }
}
#endif

// ADS-B fetch runs on its own task: the HTTPS request blocks for ~1-2 s, and
// keeping it off the main loop lets the radar keep redrawing (dead-reckoned) at
// 4 Hz throughout. The task publishes into the shared aircraft buffer under a
// lock; the render loop reads a snapshot.
void adsbFetchTask(void*) {
  for (;;) {
    if (WiFi.status() == WL_CONNECTED) {
      services::adsb::fetchUpdate(services::location::lat(),
                                  services::location::lon(),
                                  ui::radar::fetchRadiusKm());
    }
    vTaskDelay(pdMS_TO_TICKS(config::kAdsbFetchIntervalMs));
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  delay(500);
  Serial.println();
  Serial.println("Plane Radar");
#if defined(BOARD_HAS_PSRAM)
  Serial.printf("PSRAM: %s, size %u B, free %u B | internal heap free %u B\n",
                psramFound() ? "found" : "NOT FOUND",
                static_cast<unsigned>(ESP.getPsramSize()),
                static_cast<unsigned>(ESP.getFreePsram()),
                static_cast<unsigned>(ESP.getFreeHeap()));
#endif

  bootButtonInit();
  displayInit();
  if (wifiShowsSetupScreenOnBoot()) {
    statusScreenPortal();
  }
  services::location::init();
  ui::radar::rangeInit();
  services::adsb::init();

  if (wifiSetupConnect()) {
    showRadarIfConnected();
  }

  // Start the background ADS-B fetch (pinned to core 0, away from the render
  // loop on core 1). It checks Wi-Fi state each cycle.
  xTaskCreatePinnedToCore(adsbFetchTask, "adsb", 16384, nullptr, 1, nullptr, 0);
}

void loop() {
  handleBootButton();
  wifiLoop();

#if PLANE_RADAR_BLE_SETUP
  if (pumpLocationSetup()) {
    delay(10);
    return;
  }
#endif

  if (WiFi.status() != WL_CONNECTED) {
    if (g_radar_visible) {
      Serial.println("WiFi lost — will reconnect");
      g_radar_visible = false;
    }

    if (g_wifi_down_since == 0) {
      g_wifi_down_since = millis();
    }

    const unsigned long down_ms = millis() - g_wifi_down_since;
    if (down_ms >= config::kWifiDownGraceMs &&
        millis() - g_last_reconnect_ms >= config::kWifiReconnectIntervalMs) {
      g_last_reconnect_ms = millis();
      if (wifiReconnect()) {
        g_wifi_down_since = 0;
        showRadarIfConnected();
      }
    }
  } else {
    g_wifi_down_since = 0;
    if (!g_radar_visible) {
      showRadarIfConnected();
    } else {
#if PLANE_RADAR_ENHANCED_UI
      // ~30 fps smooth view (this loop runs on core 1; fetch is on core 0).
      ui::radarDisplayTick();
#else
      if (millis() - g_last_redraw_ms >= config::kRadarRedrawIntervalMs) {
        // Redraw at 4 Hz with dead-reckoned positions; the ADS-B fetch runs on
        // its own task (adsbFetchTask).
        g_last_redraw_ms = millis();
        ui::radarDisplayRefreshAircraft();
      }
#endif
    }
  }

#if PLANE_RADAR_ENHANCED_UI
  delay(1);
#else
  delay(10);
#endif
}
