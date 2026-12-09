#pragma once

#include <cstdint>

#include <driver/gpio.h>

namespace config {

// --- Wi-Fi portal ---
constexpr char kPortalApName[] = "PlaneRadar-Setup";
/** Setup AP password; empty = open network (the Wi-Fi QR code then uses T:nopass). */
constexpr char kPortalApPassword[] = "";

// --- BLE setup (Web Bluetooth page) — S3 env sets -DPLANE_RADAR_BLE_SETUP=1 ---
#ifndef PLANE_RADAR_BLE_SETUP
#define PLANE_RADAR_BLE_SETUP 0
#endif
/** Setup page (docs/setup/index.html on GitHub Pages). The QR code encodes this
 *  plus "?d=<BLE name>". Override at build time with
 *  -DPLANE_RADAR_SETUP_URL=\"https://...\" (see platformio.ini). */
#ifndef PLANE_RADAR_SETUP_URL
#define PLANE_RADAR_SETUP_URL "https://bjincy.github.io/ESP32-Plane-Radar/setup/"
#endif
constexpr char kSetupUrl[] = PLANE_RADAR_SETUP_URL;
/** Location-only BLE setup gives up after this long (tap also cancels). */
constexpr unsigned long kLocationSetupTimeoutMs = 5UL * 60UL * 1000UL;
constexpr char kPortalIp[] = "192.168.4.1";
/** mDNS host (no ".local" suffix); browser: http://plane-radar.local */
constexpr char kPortalHostname[] = "plane-radar";
constexpr char kPortalHostUrl[] = "plane-radar.local";

/** Per-attempt STA connect wait (ms); retried kWifiConnectAttempts times. */
constexpr unsigned long kWifiConnectAttemptMs = 15000;
constexpr uint8_t kWifiConnectAttempts = 3;
constexpr unsigned long kWifiPortalTimeoutSec = 0;  // 0 = no timeout while configuring
constexpr unsigned long kWifiConnectingFrameMs = 50;
/** Wait after disconnect before reconnecting (avoids portal on brief drops). */
constexpr unsigned long kWifiDownGraceMs = 4000;
/** Minimum interval between background reconnect tries. */
constexpr unsigned long kWifiReconnectIntervalMs = 15000;

// --- Board-specific pins ------------------------------------------------
// Select the target with a build flag (see platformio.ini):
//   -DPLANE_RADAR_BOARD_XIAO_ESP32S3   Seeed XIAO ESP32S3 (8 MB flash, 8 MB OPI PSRAM)
//   (default, no flag)                 ESP32-C3 Super Mini
#if defined(PLANE_RADAR_BOARD_XIAO_ESP32S3)

// User button on D0 (GPIO 1) to GND, active LOW with INPUT_PULLUP. The XIAO's
// own BOOT button is only for download mode, so an external tactile switch is used.
constexpr gpio_num_t kBootPin = GPIO_NUM_1;
constexpr char kButtonName[] = "BUTTON";

// GC9A01 on SPI2_HOST (FSPI): SCL=D8, SDA=D10, CS=D1, DC=D2, RST=D3. No backlight pin.
constexpr gpio_num_t kDisplayPinRst = GPIO_NUM_4;   // D3
constexpr gpio_num_t kDisplayPinCs = GPIO_NUM_2;    // D1
constexpr gpio_num_t kDisplayPinDc = GPIO_NUM_3;    // D2
constexpr gpio_num_t kDisplayPinMosi = GPIO_NUM_9;  // D10, display SDA
constexpr gpio_num_t kDisplayPinSclk = GPIO_NUM_7;  // D8, display SCL

// The S3 has 8 MB of PSRAM: keep the radar frame buffer there as full RGB565.
constexpr bool kFrameSpriteInPsram = true;
constexpr bool kFrameSpriteRgb565 = true;

#ifndef PLANE_RADAR_DISPLAY_SPI_HZ
#define PLANE_RADAR_DISPLAY_SPI_HZ 40000000UL
#endif

#else  // ESP32-C3 Super Mini (original wiring)

constexpr gpio_num_t kBootPin = GPIO_NUM_9;  // on-board BOOT button, active LOW
constexpr char kButtonName[] = "BOOT";

constexpr gpio_num_t kDisplayPinRst = GPIO_NUM_0;
constexpr gpio_num_t kDisplayPinCs = GPIO_NUM_1;
constexpr gpio_num_t kDisplayPinDc = GPIO_NUM_10;
constexpr gpio_num_t kDisplayPinMosi = GPIO_NUM_3;  // display SDA
constexpr gpio_num_t kDisplayPinSclk = GPIO_NUM_4;  // display SCL

// Internal RAM is tight on the C3: 1 byte/pixel frame buffer (RGB332).
constexpr bool kFrameSpriteInPsram = false;
constexpr bool kFrameSpriteRgb565 = false;

#ifndef PLANE_RADAR_DISPLAY_SPI_HZ
#define PLANE_RADAR_DISPLAY_SPI_HZ 40000000UL
#endif

#endif

// --- Enhanced radar UI (trails, smooth motion, colours, sweep, detail card) ---
// Turned on by the S3 env (-DPLANE_RADAR_ENHANCED_UI=1); off on the C3.
#ifndef PLANE_RADAR_ENHANCED_UI
#define PLANE_RADAR_ENHANCED_UI 0
#endif

// --- Button timing ---
#if PLANE_RADAR_ENHANCED_UI
/** Hold this long to wipe Wi-Fi and reboot into the setup portal. */
constexpr unsigned long kBootResetHoldMs = 6000UL;
/** Presses longer than this are not taps (so a hold never cycles the range). */
constexpr unsigned long kBootTapMaxMs = 1000UL;
/** Hold >= this, release before kBootResetHoldMs: BLE location-only setup. */
constexpr unsigned long kBootLocationHoldMs = 3000UL;
#else
constexpr unsigned long kBootLocationHoldMs = 0;  // not used on the C3
constexpr unsigned long kBootResetHoldMs = 3000UL;
constexpr unsigned long kBootTapMaxMs = kBootResetHoldMs;  // original behaviour
#endif
/** Ignore button taps shorter than this (debounce). */
constexpr unsigned long kBootTapMinMs = 40UL;
/** Two taps within this window = double-tap (radar <-> closest-plane card). */
constexpr unsigned long kDoubleTapWindowMs = 350UL;

// --- Display: GC9A01 1.28" round 240×240 (SPI) ---
constexpr int kDisplayWidth = 240;
constexpr int kDisplayHeight = 240;

/** 40 MHz is safe with hand-wired jumpers; override with -DPLANE_RADAR_DISPLAY_SPI_HZ=80000000 on short wires. */
constexpr uint32_t kDisplaySpiWriteHz = PLANE_RADAR_DISPLAY_SPI_HZ;
// GC9A01 modules often need invert + BGR for correct black/green output
constexpr bool kDisplayInvert = true;
constexpr bool kDisplayRgbOrder = true;

// --- Radar center defaults (overridden via WiFi setup portal) ---
constexpr double kDefaultRadarLat = 52.3676;
constexpr double kDefaultRadarLon = 4.9041;

/** Poll adsb.fi (API public limit: 1 req/s). */
constexpr unsigned long kAdsbFetchIntervalMs = 5000;
/** Redraw cadence; aircraft are dead-reckoned along their track/speed so motion
 *  is smooth. ~4 Hz = 250 ms (panel scanout caps at ~24 Hz; the full-frame
 *  recompose+present is the practical limit ~10-15 Hz). */
constexpr unsigned long kRadarRedrawIntervalMs = 250;
/** Legacy scale unused — fetch uses radar::fetchRadiusKm() to screen edge. */
constexpr float kAdsbFetchRadiusScale = 1.0f;
/** false = hide aircraft with alt_baro "ground"; true = show them too. */
constexpr bool kAdsbShowGroundAircraft = false;

// --- Enhanced radar UI tuning (used only when PLANE_RADAR_ENHANCED_UI) ---
/** Frame interval for the radar view (33 ms ~ 30 fps; render runs on core 1). */
constexpr unsigned long kRadarFrameIntervalMs = 33;
/** Never dead-reckon a position fix further than this past its measurement. */
constexpr unsigned long kMaxExtrapolationMs = 25000;
/** When a fresh fix arrives, glide from the drawn position to it over this time. */
constexpr unsigned long kPositionBlendMs = 1200;
/** Corrections larger than this snap instead of gliding (and clear the trail). */
constexpr float kPositionSnapKm = 3.0f;
/** Breadcrumb trail: points kept per aircraft (<= 255: indices are uint8_t), and how often one is dropped. */
constexpr int kTrailPoints = 16;  // x 2 s = ~32 s of trail
constexpr unsigned long kTrailSampleMs = 2000;
/** Trail brightness at the newest point (0-255 blend toward the plane colour). */
constexpr uint8_t kTrailStartAlpha = 150;
/** Keep drawing a plane missing from the latest fetch for this long. */
constexpr unsigned long kAircraftHoldMs = 12000;
/** Forget a plane (and its trail) after it has been absent this long. */
constexpr unsigned long kTrackPruneMs = 30000;
/** Tracked-aircraft table size (lives in PSRAM). */
constexpr int kMaxTrackedAircraft = 96;
/** Radar sweep: one revolution per period; glow tail length and strength. */
constexpr unsigned long kSweepPeriodMs = 4000;
constexpr int kSweepTailDeg = 70;
/** Peak green added by the phosphor glow (0-63 of the 6-bit green channel). */
constexpr int kSweepGlowMax = 18;
/** Emergency traffic blink period. */
constexpr unsigned long kEmergencyBlinkMs = 600;
/** Closest-plane card redraw interval. */
constexpr unsigned long kCardRefreshMs = 200;
/** All-time stats are written to flash at most this often, and only if changed. */
constexpr unsigned long kStatsSaveIntervalMs = 60000;
/** Unique-aircraft counter changes alone are flushed this rarely. */
constexpr unsigned long kStatsCountSaveIntervalMs = 15UL * 60UL * 1000UL;
/** Stats page redraw interval. */
constexpr unsigned long kStatsRefreshMs = 500;
/** Reset-all-time confirmation prompt times out after this. */
constexpr unsigned long kStatsResetConfirmMs = 10000;
/** Log measured radar fps to Serial this often (0 = off). */
constexpr unsigned long kFpsLogIntervalMs = 10000;

// --- UI colors (RGB565) — status screens ---
constexpr uint16_t kColorBlack = 0x0000;
constexpr uint16_t kColorYellow = 0xFFE0;
constexpr uint16_t kTextOnYellow = kColorBlack;
constexpr uint16_t kTextOnBlack = 0xFFFF;

}  // namespace config
