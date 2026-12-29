# Plane Radar

> **Just a hobby project. I'm a regular guy tinkering with AI on my own and making my own things for fun.**
>
> The original project is [ESP32 Plane Radar by MatixYo](https://github.com/MatixYo/ESP32-Plane-Radar). My own changes for the Seeed XIAO ESP32S3 are on the [`xiao-esp32s3-port`](https://github.com/bjincy/ESP32-Plane-Radar/tree/xiao-esp32s3-port) branch.

<img width="800" height="450" alt="plane-radar" src="https://github.com/user-attachments/assets/716d0992-dab8-47ba-8f1a-2aec7f607419" />

**3D printed case (STL + assembly):** [MakerWorld](https://makerworld.com/en/models/2872376-esp32-plane-radar-live-ads-b-on-a-round-display#profileId-3207083) · **Firmware:** [Releases](https://github.com/MatixYo/ESP32-Plane-Radar/releases)

Firmware for an **ESP32-C3 Super Mini** and a **1.28″ round GC9A01** display (240×240). Shows a circular **ADS-B radar** around your configured location, with **WiFiManager** for first-time setup.

## What it does

1. **Wi‑Fi setup** (if needed) — captive portal on AP **`PlaneRadar-Setup`**
2. **Radar** — live aircraft from [adsb.fi](https://opendata.adsb.fi/) on a sonar-style grid

After Wi‑Fi is saved, the device reconnects automatically; the radar runs in the main loop with periodic ADS-B updates (~5 s).

## Controls (BOOT, GPIO 9, active LOW)

| Action | Effect |
|--------|--------|
| **Short tap** | Cycle range preset (5 → 10 → 15 → 25 km); saved to flash |
| **Hold 3 s** | Clear Wi‑Fi, location, and units; reboot into setup portal |

During setup you can also hold BOOT at power-on to force a credential reset (same as the long press).

## Wi‑Fi setup portal

**First-time setup** (no saved Wi‑Fi):

1. Connect to **`PlaneRadar-Setup`**
2. Open **`http://plane-radar.local`** (preferred) or **`http://192.168.4.1`** — both are shown on the yellow setup screen; captive portal may open automatically
3. Set home Wi‑Fi, then save

**Reconfigure anytime** (after the device is on your network):

1. Open **`http://plane-radar.local`** or **`http://<device-ip>`** (e.g. from your router or serial log at boot)
2. Change Wi‑Fi, location, units, or runway overlay; save

The same portal runs on the setup AP and on the device’s LAN IP while connected to Wi‑Fi. mDNS hostname is `plane-radar` → **plane-radar.local** (`kPortalHostname` in `config.h`). Some clients resolve `.local` slowly; use the IP if needed.

**Custom fields** (stored in NVS):

| Field | Purpose |
|-------|---------|
| **Latitude / Longitude** | Radar center and ADS-B query position (defaults in `config.h` until set) |
| **Display distances in miles** | Ring scale label in **mi** instead of **km** (e.g. `6mi` vs `10km`) |
| **Show airport runways** | Major-airport runway overlay on the radar (off to hide) |

After a reset, the device reboots and shows the setup screen immediately (no “Connecting” loop on stale credentials).

## Radar display

### Grid

- Dark blue background, subdued green rings and crosshairs
- White **N / S / E / W** at the bezel; range label on the **east** spoke (ring 3 = ¾ of outer radius)
- White center dot

Layout and colors: `include/ui/radar_theme.h`.

### Range presets

| Ring 3 label | Outer radius (aircraft scale) |
|------------|-------------------------------|
| 5 km / 3 mi | ~6.7 km |
| 10 km / 6 mi | ~13.3 km (default) |
| 15 km / 9 mi | ~20 km |
| 25 km / 16 mi | ~33.3 km |

Preset and miles/km choice persist across reboot (`planeradar` NVS namespace).

### Runways

- Major airports from OurAirports (`large_airport`); all open runway strips in range (helipads excluded)
- Teal runway lines with one ICAO label per airport (e.g. `KJFK`); toggle in the Wi‑Fi setup portal
- Update the embedded list: `python3 scripts/build_large_airports.py`

### Aircraft

- **Inside the outer ring** — red heading triangle, magenta speed vector (clipped at the ring), callsign / type / altitude tags
- **Outside the ring** (still within ADS-B fetch) — small **red dot on the screen rim** at the correct bearing (direction cue; not distance-accurate past the ring)
- **Tags** — placed toward the **center**: west (left) → tag on the **right** of the symbol; east (right) → tag on the **left**

As range decreases (or aircraft approach), targets move inward; beyond-ring dots become full symbols when they cross the outer ring.

### ADS-B

- Source: `https://opendata.adsb.fi/api/v3/`
- Fetch radius: `ui::radar::fetchRadiusKm()` — scales with the active preset to roughly the screen edge (so rim dots have data)
- Poll interval: `kAdsbFetchIntervalMs` (5 s) in `config.h`
- Ground aircraft hidden by default (`kAdsbShowGroundAircraft`)

## Configuration

Edit **`include/config.h`** for hardware and behavior:

| Area | Keys / notes |
|------|----------------|
| Portal | `kPortalApName`, `kPortalIp`, `kPortalHostname` / `kPortalHostUrl` (mDNS; needs `-DWM_MDNS` in `platformio.ini`) |
| Wi‑Fi timing | connect attempts, reconnect grace, portal timeout (`0` = no timeout) |
| BOOT / button | `kBootPin` (per-board, `#if PLANE_RADAR_BOARD_XIAO_ESP32S3`), `kButtonName`, `kBootResetHoldMs`, `kBootTapMinMs` |
| Display SPI | pins, `kDisplayInvert`, `kDisplayRgbOrder`, `kDisplaySpiWriteHz` |
| Default location | `kDefaultRadarLat`, `kDefaultRadarLon` (until portal overrides) |
| ADS-B | `kAdsbFetchIntervalMs`, `kAdsbShowGroundAircraft` |

Range presets: `include/ui/radar_range.h` (`kRangePresets`).

## Project layout

```
include/
  config.h
  hardware/
    lgfx_config.hpp
    display.h
    display_font.h
  data/
    large_airports.h
  ui/
    radar_theme.h
    radar_range.h
    radar_display.h
    runway_overlay.h
    status_screens.h
  services/
    wifi_setup.h
    radar_location.h
    adsb_client.h
data/
  ui_font.vlw              — embedded smooth UI font (Noto Sans Bold)
scripts/
  build_large_airports.py
  build_airports_db.py
src/
  main.cpp
  data/
    large_airports_data.cpp
  hardware/
  ui/               (radar_display, radar_fx.inl, airport_overlay, ...)
  services/         (..., stats)
```

## Wiring (GC9A01 ↔ ESP32-C3 Super Mini)

| Display | ESP32-C3 |
|---------|----------|
| VCC | 3V3 |
| GND | GND |
| RST | GPIO **0** |
| CS | GPIO **1** |
| DC | GPIO **10** |
| SDA (MOSI) | GPIO **3** |
| SCL (SCLK) | GPIO **4** |
| BOOT (user) | GPIO **9** |

## Wiring (GC9A01 ↔ Seeed XIAO ESP32S3)

Build with `pio run -e xiao_esp32s3` (8 MB flash, 8 MB OPI PSRAM, `default_8MB.csv`).

| Display | XIAO ESP32S3 |
|---------|--------------|
| VCC | 3V3 |
| GND | GND |
| SCL (SCLK) | D8 (GPIO **7**) |
| SDA (MOSI) | D10 (GPIO **9**) |
| CS | D1 (GPIO **2**) |
| DC | D2 (GPIO **3**) |
| RST | D3 (GPIO **4**) |
| Button (to GND, active LOW) | D0 (GPIO **1**) |

No backlight pin is used. The radar frame buffer is a 240×240 RGB565 sprite in PSRAM.
Display SPI is 40 MHz by default; override with `-DPLANE_RADAR_DISPLAY_SPI_HZ=80000000UL`.
If upload fails, hold BOOT on the XIAO, tap RESET, release BOOT.

### XIAO ESP32S3 enhanced radar (`-DPLANE_RADAR_ENHANCED_UI=1`, S3 env only)

- ~30 fps rendering on core 1 (ADS-B fetch stays on core 0); planes dead-reckon from
  `seen_pos` (capped at 25 s) and glide to each fresh fix instead of snapping.
- Fading breadcrumb trails (last 16 points, one every 2 s, about 32 s) per ICAO hex, kept in PSRAM.
- Phosphor sweep: rotating green beam with a fading glow (one turn every 4 s).
- Colours: altitude gradient orange (low) → yellow → lime → teal → sky → deep blue
  (42,000 ft+); grey = on ground; light grey = no altitude. Overrides: magenta + diamond
  = military (`dbFlags & 1`); white + ring = helicopter (category A7); red, blinking,
  pulsing ring = emergency (squawk 7500/7600/7700 or `emergency` field).
- Tuning knobs: `include/config.h` → "Enhanced radar UI tuning".

- Button: tap = next range; double-tap = cycle radar → closest-aircraft card → stats → radar;
  hold 3–6 s and release = Bluetooth location update (Wi-Fi untouched); hold 6 s = reset Wi-Fi.

#### Stats pages

Double-tap twice from the radar to reach the stats view. A single tap there flips between
**POWER-ON** (since boot, RAM) and **ALL-TIME** (kept in flash). Each page shows the highest
altitude, fastest ground speed, closest approach and farthest plane (callsign or hex, type and
how long ago), plus aircraft seen and military / helicopter / emergency counts.

- Aircraft are de-duplicated by ICAO hex within a session. The all-time counts are the sum of
  per-session counts (a plane seen on two days counts twice).
- "Farthest" is bounded by the fetch radius (about 1.1× the outer ring of the current range).
- All-time records live in NVS namespace `stats`. They are written only when something changed,
  at most once a minute (records) or once per 15 min (only the seen-aircraft counter changed).
  Up to that long of data can be lost on a power cut. Distance records are cleared if you move
  home by more than 5 km.
- Reset all-time: on the ALL-TIME page hold the button 3–6 s and release (red prompt), then hold
  3–6 s and release again within 10 s. A tap cancels. The 6 s Wi-Fi wipe is unaffected.
- "Ago" needs the wall clock (SNTP, starts once Wi-Fi is up); until then it counts from boot or
  shows `--`.

#### Airport overlay (S3)

`scripts/build_airports_db.py` turns OurAirports `airports.csv` + `runways.csv` (public domain)
into `src/data/airports_db_data.cpp` (large + medium worldwide, plus small fields with a paved
runway of at least 3,000 ft or scheduled service; ~10.4k airports, ~12.6k runways, ~450 KB flash).
Regenerate with `python3 scripts/build_airports_db.py` (downloads the CSVs, or pass local paths).
Drawn dim under trails and planes, honouring the "Show airport runways" portal setting: runway
lines when long enough on screen (large airports drawn thicker), otherwise a small ring; small
fields only at the two tightest ranges (or anywhere when few are in range); labels (IATA, else
ICAO) where they don't collide, small-field labels only at the tightest range.

### Bluetooth setup page (XIAO ESP32S3)

In setup mode the screen shows one QR code: `PLANE_RADAR_SETUP_URL?d=PlaneRadar-XXXX`.
It opens `docs/setup/index.html` (served by GitHub Pages), which talks to the radar over
Web Bluetooth (Chrome on Android; Bluefy on iPhone): pick Wi-Fi from the radar's scan,
enter the password, tap "Use my location", save. The captive portal (AP
`PlaneRadar-Setup`) runs at the same time as a fallback. The C3 keeps the captive portal
with a single Wi-Fi-join QR code.

Rebuild with your page URL:

```bash
PLATFORMIO_BUILD_FLAGS='-DPLANE_RADAR_SETUP_URL=\"https://YOU.github.io/ESP32-Plane-Radar/setup/\"' \
  pio run -e xiao_esp32s3 -t merge
```

Publish the page: GitHub repo → Settings → Pages → Source "Deploy from a branch" →
branch `main` (or yours), folder `/docs` → Save. The page is then at
`https://YOU.github.io/ESP32-Plane-Radar/setup/`.

## Build

```bash
pio run -t upload
pio device monitor
```

- PlatformIO env: **`supermini`**
- Serial: **115200** baud
- USB CDC on boot enabled in `platformio.ini` for the Super Mini

### Web-flashable release image

Single `.bin` for [esptool-js](https://espressif.github.io/esptool-js/) and similar tools (ESP32-C3, 4 MB, flash at **0x0**):

```bash
chmod +x scripts/merge-firmware.sh   # once
./scripts/merge-firmware.sh
```

Writes `release/plane-radar-merged.bin`. Skip rebuild if firmware is already built:

```bash
./scripts/merge-firmware.sh --no-build
```

Or via PlatformIO only (output: `.pio/build/supermini/firmware-merged.bin`):

```bash
pio run -e supermini
pio run -t merge -e supermini
```

Put the board in download mode (hold **BOOT**, tap **RESET**), then flash with Chrome/Edge over USB.

### CI and releases (GitHub Actions)

| Workflow | When | Output |
|----------|------|--------|
| [Build](.github/workflows/build.yml) | Push / PR to `main` | Artifact `plane-radar-supermini` (merged + split `.bin` files, ~90 days) |
| [Release](.github/workflows/release.yml) | Git tag `v*` (e.g. `v1.0.0`) | GitHub Release asset `plane-radar-v1.0.0.bin` + `.sha256` |

To ship a version users can download:

```bash
git tag v1.0.0
git push origin v1.0.0
```

The release workflow builds firmware in CI and attaches the merged image to the release. Download from **Releases** on GitHub, then flash at **0x0** (ESP32-C3, 4 MB).

## Dependencies

- [LovyanGFX](https://github.com/lovyan03/LovyanGFX)
- [WiFiManager](https://github.com/tzapu/WiFiManager)
- [ArduinoJson](https://github.com/bblanchon/ArduinoJson)
