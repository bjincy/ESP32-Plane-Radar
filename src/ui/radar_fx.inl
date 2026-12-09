// Enhanced radar view for boards with PSRAM (XIAO ESP32S3).
//
// Included from radar_display.cpp *inside* its anonymous namespace, so it can
// reuse the grid, symbol, tag and projection helpers defined there. Compiled
// only when PLANE_RADAR_ENHANCED_UI is set (the C3 build never sees it).
//
//  - Tracked-aircraft table (PSRAM), keyed by ICAO hex, fed from adsb snapshots.
//  - Smooth motion: dead-reckoning from each fix's measurement time (seen_pos),
//    capped at kMaxExtrapolationMs; fresh fixes glide in over kPositionBlendMs.
//  - Breadcrumb trails (kTrailPoints per plane) fading with age.
//  - Altitude gradient + special-traffic colours (military / heli / emergency).
//  - Phosphor sweep: additive green glow behind a rotating beam.
//  - Closest-plane detail card and the stats pages (services/stats).
//
// Everything here runs on the render loop (core 1). The only cross-thread data
// is the adsb snapshot, copied under the adsb mutex by snapshotAircraft().

constexpr float kFxDegToRad = 0.01745329252f;
constexpr int kAngleSteps = 4096;  // angle LUT resolution (full turn)
constexpr uint16_t kAngleOutside = 0xFFFF;

void drawHoldHint();

struct TrailPoint {
  float lat;
  float lon;
  uint32_t ms;
};

struct Track {
  bool used;
  services::adsb::Aircraft ac;  // latest data for this aircraft
  uint32_t fix_ms;              // millis() at which ac.lat/lon was measured
  uint32_t last_present_ms;     // millis() of the last fetch that listed it
  float off_lat;                // blend offset (old drawn pos - new prediction)
  float off_lon;
  uint32_t blend_start_ms;
  TrailPoint trail[config::kTrailPoints];
  uint8_t trail_count;
  uint8_t trail_head;           // index of the newest point
  uint32_t last_trail_ms;
  // Per-frame results.
  bool visible;
  float disp_lat;
  float disp_lon;
  float dist_km;
};

struct GridKey {
  uint8_t range = 0xFF;
  bool miles = false;
  bool runways = false;
  double lat = 0.0;
  double lon = 0.0;
};

Track* s_tracks = nullptr;
uint16_t* s_angle_lut = nullptr;
unsigned long s_tracks_gen = 0;
LGFX_Sprite s_grid(&tft);
bool s_fx_init_done = false;
bool s_fx_ok = false;
bool s_grid_valid = false;
GridKey s_grid_key;
enum class View : uint8_t { kRadar, kCard, kStats };
View s_view = View::kRadar;
uint8_t s_stats_page = 0;          // 0 = since power-on, 1 = all-time
uint32_t s_reset_confirm_ms = 0;   // millis() when reset confirmation was armed (0 = off)
uint32_t s_last_frame_ms = 0;
uint32_t s_fps_window_ms = 0;
uint32_t s_fps_frames = 0;
uint32_t s_fps_busy_ms = 0;

void* fxCalloc(size_t count, size_t size) {
  void* p = heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (p == nullptr) {
    p = calloc(count, size);  // no PSRAM: fall back to internal RAM
  }
  return p;
}

/** Pixel -> beam angle (0 = north, clockwise), or kAngleOutside past the grid. */
void buildAngleLut() {
  const int r_max = radar::kGridOuterRadius;
  for (int y = 0; y < radar::kSize; ++y) {
    for (int x = 0; x < radar::kSize; ++x) {
      const int dx = x - radar::kCenterX;
      const int dy = y - radar::kCenterY;
      uint16_t v = kAngleOutside;
      if (dx * dx + dy * dy <= r_max * r_max) {
        float a = atan2f(static_cast<float>(dx), static_cast<float>(-dy));
        if (a < 0.0f) a += 6.283185307f;
        v = static_cast<uint16_t>(a * (kAngleSteps / 6.283185307f)) &
            (kAngleSteps - 1);
      }
      s_angle_lut[y * radar::kSize + x] = v;
    }
  }
}

bool fxInit() {
  if (s_fx_init_done) {
    return s_fx_ok;
  }
  s_fx_init_done = true;
  if (!config::kFrameSpriteRgb565 || !ensureFrameSprite()) {
    Serial.println("radar fx: needs the RGB565 frame sprite; using classic view");
    return false;
  }
  s_tracks = static_cast<Track*>(
      fxCalloc(config::kMaxTrackedAircraft, sizeof(Track)));
  s_angle_lut = static_cast<uint16_t*>(
      fxCalloc(radar::kSize * radar::kSize, sizeof(uint16_t)));
  s_grid.setColorDepth(lgfx::color_depth_t::rgb565_2Byte);
  s_grid.setPsram(true);
  const bool grid_ok = s_grid.createSprite(radar::kSize, radar::kSize) != nullptr;
  if (s_tracks == nullptr || s_angle_lut == nullptr || !grid_ok) {
    Serial.println("radar fx: allocation failed; using classic view");
    return false;
  }
  buildAngleLut();
  s_fx_ok = true;
  Serial.printf("radar fx: %d tracks (%u B), grid cache + angle LUT in PSRAM; "
                "free PSRAM %u B, internal %u B\n",
                config::kMaxTrackedAircraft,
                static_cast<unsigned>(config::kMaxTrackedAircraft * sizeof(Track)),
                static_cast<unsigned>(ESP.getFreePsram()),
                static_cast<unsigned>(ESP.getFreeHeap()));
  return true;
}

// --- Colours --------------------------------------------------------------

/** Logical RGB -> panel colour, with the same R/B swap initPalette() uses. */
uint16_t fxColor(uint8_t r, uint8_t g, uint8_t b) {
  return config::kDisplayRgbOrder ? lgfx::color565(b, g, r)
                                  : lgfx::color565(r, g, b);
}

/** Linear blend of two RGB565 colours; alpha 255 = all `fg`. */
uint16_t blend565(uint16_t fg, uint16_t bg, uint8_t alpha) {
  const uint32_t a = alpha;
  const uint32_t ia = 255 - a;
  const uint32_t r = (((fg >> 11) & 31) * a + ((bg >> 11) & 31) * ia) / 255;
  const uint32_t g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * ia) / 255;
  const uint32_t b = ((fg & 31) * a + (bg & 31) * ia) / 255;
  return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

struct AltStop {
  int32_t ft;
  uint8_t r, g, b;
};

// Warm (low) -> cool (high).
constexpr AltStop kAltStops[] = {
    {0, 255, 110, 0},       // orange
    {5000, 255, 210, 0},    // amber / yellow
    {12000, 120, 255, 60},  // lime
    {22000, 0, 230, 200},   // teal
    {32000, 0, 160, 255},   // sky blue
    {42000, 90, 100, 255},  // deep blue
};

uint16_t altitudeColor(const services::adsb::Aircraft& ac) {
  if (ac.on_ground) {
    return fxColor(150, 150, 150);  // ground traffic: neutral grey
  }
  if (ac.alt_ft == services::adsb::kAltUnknown) {
    return fxColor(210, 210, 210);  // no altitude reported: light grey
  }
  const int32_t ft = ac.alt_ft;
  constexpr size_t n = sizeof(kAltStops) / sizeof(kAltStops[0]);
  if (ft <= kAltStops[0].ft) {
    return fxColor(kAltStops[0].r, kAltStops[0].g, kAltStops[0].b);
  }
  for (size_t i = 1; i < n; ++i) {
    if (ft <= kAltStops[i].ft) {
      const AltStop& a = kAltStops[i - 1];
      const AltStop& b = kAltStops[i];
      const float t = static_cast<float>(ft - a.ft) / static_cast<float>(b.ft - a.ft);
      auto mix = [t](uint8_t x, uint8_t y) {
        return static_cast<uint8_t>(x + (static_cast<float>(y) - x) * t);
      };
      return fxColor(mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b));
    }
  }
  return fxColor(kAltStops[n - 1].r, kAltStops[n - 1].g, kAltStops[n - 1].b);
}

uint16_t colorEmergency() { return fxColor(255, 0, 0); }
uint16_t colorMilitary() { return fxColor(255, 0, 255); }
uint16_t colorHelicopter() { return fxColor(255, 255, 255); }

/** Body colour for a plane: special traffic overrides the altitude gradient. */
uint16_t planeColor(const services::adsb::Aircraft& ac) {
  using namespace services::adsb;
  if (ac.flags & kFlagEmergency) return colorEmergency();
  if (ac.flags & kFlagMilitary) return colorMilitary();
  if (ac.flags & kFlagHelicopter) return colorHelicopter();
  return altitudeColor(ac);
}

bool blinkPhaseOn(uint32_t now) {
  return (now % config::kEmergencyBlinkMs) < (config::kEmergencyBlinkMs * 6 / 10);
}

// --- Tracking & motion ----------------------------------------------------

float cosCenterLat() {
  return cosf(static_cast<float>(services::location::lat()) * kFxDegToRad);
}

/** Dead-reckoned position of the latest fix at `now`, capped. */
void predictLatLon(const Track& t, uint32_t now, float* lat, float* lon) {
  *lat = t.ac.lat;
  *lon = t.ac.lon;
  if (t.ac.gs_knots <= 0.0f) {
    return;
  }
  int32_t age = static_cast<int32_t>(now - t.fix_ms);
  if (age < 0) age = 0;
  if (age > static_cast<int32_t>(config::kMaxExtrapolationMs)) {
    age = static_cast<int32_t>(config::kMaxExtrapolationMs);
  }
  const float dist_km = t.ac.gs_knots * 1.852f * (static_cast<float>(age) / 3600000.0f);
  const float rad = t.ac.track_deg * kFxDegToRad;
  float cos_lat = cosf(t.ac.lat * kFxDegToRad);
  if (cos_lat < 0.05f) cos_lat = 0.05f;
  *lat += (dist_km * cosf(rad)) / kKmPerDeg;
  *lon += (dist_km * sinf(rad)) / (kKmPerDeg * cos_lat);
}

float blendWeight(const Track& t, uint32_t now) {
  const uint32_t dt = now - t.blend_start_ms;
  if (dt >= config::kPositionBlendMs) {
    return 0.0f;
  }
  const float u = 1.0f - static_cast<float>(dt) / config::kPositionBlendMs;
  return u * u;  // ease-out glide
}

void displayLatLon(const Track& t, uint32_t now, float* lat, float* lon) {
  predictLatLon(t, now, lat, lon);
  const float w = blendWeight(t, now);
  *lat += t.off_lat * w;
  *lon += t.off_lon * w;
}

float approxKm(float dlat, float dlon, float cos_lat) {
  const float y = dlat * kKmPerDeg;
  const float x = dlon * kKmPerDeg * cos_lat;
  return sqrtf(x * x + y * y);
}

const char* trackKey(const services::adsb::Aircraft& ac) {
  return ac.hex[0] != '\0' ? ac.hex : ac.callsign;
}

Track* findOrCreateTrack(const char* key, bool* created) {
  Track* free_slot = nullptr;
  Track* oldest = nullptr;
  for (int i = 0; i < config::kMaxTrackedAircraft; ++i) {
    Track& t = s_tracks[i];
    if (!t.used) {
      if (free_slot == nullptr) free_slot = &t;
      continue;
    }
    if (strncmp(trackKey(t.ac), key, sizeof(t.ac.hex)) == 0) {
      *created = false;
      return &t;
    }
    if (oldest == nullptr || static_cast<int32_t>(t.last_present_ms - oldest->last_present_ms) < 0) {
      oldest = &t;
    }
  }
  Track* slot = free_slot != nullptr ? free_slot : oldest;
  if (slot != nullptr) {
    memset(slot, 0, sizeof(Track));
    slot->used = true;
  }
  *created = true;
  return slot;
}

/** Merge a new adsb snapshot (if one was published) into the track table. */
void ingestSnapshot(uint32_t now) {
  if (services::adsb::lastUpdateMs() == s_tracks_gen) {
    return;  // nothing new (32-bit read; the publisher writes it under its lock)
  }
  static services::adsb::Aircraft planes[services::adsb::kMaxAircraft];
  unsigned long base_ms = 0;
  const size_t n = services::adsb::snapshotAircraft(
      planes, services::adsb::kMaxAircraft, &base_ms);
  s_tracks_gen = base_ms;
  const float cos_lat = cosCenterLat();

  for (size_t i = 0; i < n; ++i) {
    const services::adsb::Aircraft& ac = planes[i];
    services::stats::observe(ac, now);
    const char* key = trackKey(ac);
    if (key[0] == '\0') {
      continue;
    }
    bool created = false;
    Track* t = findOrCreateTrack(key, &created);
    if (t == nullptr) {
      continue;
    }
    float old_lat = 0.0f;
    float old_lon = 0.0f;
    if (!created) {
      displayLatLon(*t, now, &old_lat, &old_lon);
    }
    t->ac = ac;
    t->fix_ms = static_cast<uint32_t>(base_ms) - ac.pos_age_ms;
    t->last_present_ms = static_cast<uint32_t>(base_ms);
    if (created) {
      t->off_lat = t->off_lon = 0.0f;
      t->blend_start_ms = now;
      continue;
    }
    float new_lat = 0.0f;
    float new_lon = 0.0f;
    predictLatLon(*t, now, &new_lat, &new_lon);
    const float dlat = old_lat - new_lat;
    const float dlon = old_lon - new_lon;
    if (approxKm(dlat, dlon, cos_lat) > config::kPositionSnapKm) {
      t->off_lat = t->off_lon = 0.0f;  // big correction: snap, restart trail
      t->trail_count = 0;
    } else {
      t->off_lat = dlat;
      t->off_lon = dlon;
    }
    t->blend_start_ms = now;
  }
}

/** Prune stale tracks, compute display positions, drop trail breadcrumbs. */
void updateTracks(uint32_t now) {
  for (int i = 0; i < config::kMaxTrackedAircraft; ++i) {
    Track& t = s_tracks[i];
    if (!t.used) {
      continue;
    }
    const uint32_t absent = now - t.last_present_ms;
    if (absent > config::kTrackPruneMs) {
      t.used = false;
      continue;
    }
    t.visible = absent <= config::kAircraftHoldMs;
    if (!t.visible) {
      continue;
    }
    displayLatLon(t, now, &t.disp_lat, &t.disp_lon);
    float dx = 0.0f;
    float dy = 0.0f;
    offsetKmFromCenter(t.disp_lat, t.disp_lon, &dx, &dy, &t.dist_km);
    // Only planes the feed still lists (not held/extrapolated leftovers).
    if (absent <= config::kAdsbFetchIntervalMs + 3000) {
      services::stats::observeDistance(t.ac, t.dist_km, now);
    }

    if (t.trail_count == 0 || now - t.last_trail_ms >= config::kTrailSampleMs) {
      t.trail_head = static_cast<uint8_t>((t.trail_head + 1) % config::kTrailPoints);
      t.trail[t.trail_head] = {t.disp_lat, t.disp_lon, now};
      if (t.trail_count < config::kTrailPoints) ++t.trail_count;
      t.last_trail_ms = now;
    }
  }
}

// --- Drawing --------------------------------------------------------------

bool gridKeyCurrent() {
  return s_grid_key.range == radar::rangeIndex() &&
         s_grid_key.miles == radar::useMiles() &&
         s_grid_key.runways == radar::showRunways() &&
         s_grid_key.lat == services::location::lat() &&
         s_grid_key.lon == services::location::lon();
}

void ensureGridCache() {
  if (s_grid_valid && gridKeyCurrent()) {
    return;
  }
  drawStaticGrid(s_grid);
  s_grid_key.range = radar::rangeIndex();
  s_grid_key.miles = radar::useMiles();
  s_grid_key.runways = radar::showRunways();
  s_grid_key.lat = services::location::lat();
  s_grid_key.lon = services::location::lon();
  s_grid_valid = true;
}

/** Phosphor sweep: add a fading green glow behind the beam, then the beam. */
void drawSweep(uint32_t now) {
  auto* buf = static_cast<uint16_t*>(s_frame.getBuffer());
  if (buf == nullptr) {
    return;
  }
  const int beam = static_cast<int>(
      (static_cast<uint64_t>(now % config::kSweepPeriodMs) * kAngleSteps) /
      config::kSweepPeriodMs);
  const int tail = config::kSweepTailDeg * kAngleSteps / 360;
  const int r = radar::kGridOuterRadius;
  const int cx = radar::kCenterX;
  const int cy = radar::kCenterY;

  // Bounding box of the wedge: centre, both arc ends, and any N/E/S/W extreme.
  int x0 = cx, x1 = cx, y0 = cy, y1 = cy;
  auto include = [&](int ang) {
    const float a = static_cast<float>(ang) * (6.283185307f / kAngleSteps);
    const int px = cx + static_cast<int>(lroundf(sinf(a) * r));
    const int py = cy - static_cast<int>(lroundf(cosf(a) * r));
    x0 = std::min(x0, px); x1 = std::max(x1, px);
    y0 = std::min(y0, py); y1 = std::max(y1, py);
  };
  include(beam);
  include((beam - tail) & (kAngleSteps - 1));
  for (int q = 0; q < kAngleSteps; q += kAngleSteps / 4) {
    if (((beam - q) & (kAngleSteps - 1)) <= tail) include(q);
  }
  x0 = std::max(0, x0 - 1); y0 = std::max(0, y0 - 1);
  x1 = std::min(radar::kSize - 1, x1 + 1); y1 = std::min(radar::kSize - 1, y1 + 1);

  for (int y = y0; y <= y1; ++y) {
    const uint16_t* lut = &s_angle_lut[y * radar::kSize];
    uint16_t* row = &buf[y * radar::kSize];
    for (int x = x0; x <= x1; ++x) {
      const uint16_t a = lut[x];
      if (a == kAngleOutside) continue;
      const int d = (beam - a) & (kAngleSteps - 1);
      if (d > tail) continue;
      const int add = config::kSweepGlowMax * (tail - d) / tail;
      if (add <= 0) continue;
      // Sprite pixels are byte-swapped RGB565; green is the middle 6 bits.
      uint16_t px = __builtin_bswap16(row[x]);
      int g = ((px >> 5) & 63) + add;
      if (g > 63) g = 63;
      px = static_cast<uint16_t>((px & ~(63 << 5)) | (g << 5));
      row[x] = __builtin_bswap16(px);
    }
  }

  const float a = static_cast<float>(beam) * (6.283185307f / kAngleSteps);
  const int bx = cx + static_cast<int>(lroundf(sinf(a) * r));
  const int by = cy - static_cast<int>(lroundf(cosf(a) * r));
  s_frame.drawLine(cx, cy, bx, by, fxColor(90, 255, 120));
}

bool onScreenInsideGrid(int x, int y) {
  return distSqFromCenter(x, y) <= radar::kGridOuterRadius * radar::kGridOuterRadius;
}

void drawTrail(const Track& t, uint16_t color, uint32_t now) {
  if (t.trail_count < 2) {
    return;
  }
  const uint16_t bg = radar::kColorBackground;
  const float max_age = static_cast<float>(config::kTrailPoints * config::kTrailSampleMs);
  int px = 0, py = 0;
  latLonToScreen(t.disp_lat, t.disp_lon, &px, &py);
  // Walk newest -> oldest (skip the newest sample: it sits under the symbol).
  for (int k = 1; k < t.trail_count; ++k) {
    const int idx = (t.trail_head - k + config::kTrailPoints) % config::kTrailPoints;
    const TrailPoint& p = t.trail[idx];
    const float age = static_cast<float>(now - p.ms);
    const float f = 1.0f - age / max_age;
    if (f <= 0.05f) break;
    const uint8_t alpha = static_cast<uint8_t>(config::kTrailStartAlpha * f);
    int x = 0, y = 0;
    latLonToScreen(p.lat, p.lon, &x, &y);
    if (!onScreenInsideGrid(x, y) || !onScreenInsideGrid(px, py)) break;
    s_frame.drawLine(px, py, x, y, blend565(color, bg, alpha / 2));
    s_frame.fillRect(x - 1, y - 1, 2, 2, blend565(color, bg, alpha));
    px = x;
    py = y;
  }
}

void drawSpecialMarker(int x, int y, const services::adsb::Aircraft& ac, uint32_t now) {
  using namespace services::adsb;
  if (ac.flags & kFlagEmergency) {
    // Pulsing double ring.
    const int pulse = static_cast<int>((now % 1000) * 6 / 1000);
    s_frame.drawCircle(x, y, 10 + pulse, colorEmergency());
    s_frame.drawCircle(x, y, 11 + pulse, colorEmergency());
  } else if (ac.flags & kFlagMilitary) {
    constexpr int d = 11;  // diamond outline
    const uint16_t c = colorMilitary();
    s_frame.drawLine(x, y - d, x + d, y, c);
    s_frame.drawLine(x + d, y, x, y + d, c);
    s_frame.drawLine(x, y + d, x - d, y, c);
    s_frame.drawLine(x - d, y, x, y - d, c);
  } else if (ac.flags & kFlagHelicopter) {
    s_frame.drawCircle(x, y, 10, colorHelicopter());  // rotor disc
  }
}

struct FxItem {
  const Track* t;
  int x;
  int y;
  int dist_sq;
};

void drawFxAircraft(uint32_t now) {
  static FxItem items[config::kMaxTrackedAircraft];
  size_t count = 0;
  const bool blink_on = blinkPhaseOn(now);

  // Trails first so symbols and tags sit on top.
  for (int i = 0; i < config::kMaxTrackedAircraft; ++i) {
    const Track& t = s_tracks[i];
    if (!t.used || !t.visible) continue;
    drawTrail(t, planeColor(t.ac), now);
  }

  for (int i = 0; i < config::kMaxTrackedAircraft; ++i) {
    const Track& t = s_tracks[i];
    if (!t.used || !t.visible) continue;
    if (isInsideOuterRingKm(t.dist_km)) {
      int x = 0, y = 0;
      latLonToScreen(t.disp_lat, t.disp_lon, &x, &y);
      items[count++] = {&t, x, y, distSqFromCenter(x, y)};
      continue;
    }
    int dx = 0, dy = 0;
    if (beyondRingEdgeDotFromLatLon(t.disp_lat, t.disp_lon, &dx, &dy)) {
      s_frame.fillSmoothCircle(dx, dy, radar::kBeyondRingDotRadiusPx, planeColor(t.ac));
    }
  }

  // Far first, so the closest plane ends up on top.
  std::sort(items, items + count,
            [](const FxItem& a, const FxItem& b) { return a.dist_sq > b.dist_sq; });

  for (size_t k = 0; k < count; ++k) {
    const services::adsb::Aircraft& ac = items[k].t->ac;
    uint16_t c = planeColor(ac);
    if ((ac.flags & services::adsb::kFlagEmergency) && !blink_on) {
      c = fxColor(255, 255, 255);  // blink red <-> white
    }
    drawSpecialMarker(items[k].x, items[k].y, ac, now);
    drawSpeedVector(items[k].x, items[k].y, ac.nose_deg, ac.track_deg, ac.gs_knots,
                    blend565(c, radar::kColorBackground, 170));
    drawHeadingTriangle(items[k].x, items[k].y, ac.nose_deg, c);
  }
  for (size_t k = 0; k < count; ++k) {
    drawAircraftTag(items[k].x, items[k].y, items[k].t->ac);
  }
}

// --- Closest-plane card ----------------------------------------------------

void cardFont(float vlw_size, const lgfx::GFXfont* gfx) {
  if (displayFontIsSmooth() && displayFontEnsureLoaded(s_frame)) {
    displayFontSetSmoothSize(s_frame, vlw_size);
  } else {
    displayFontSetBitmap(s_frame, gfx);
  }
}

const char* compass8(float deg) {
  static const char* kNames[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
  int i = static_cast<int>(lroundf(deg / 45.0f)) % 8;
  if (i < 0) i += 8;
  return kNames[i];
}

void cardRow(const char* label, const char* value, int y, uint16_t value_color) {
  cardFont(0.95f, &fonts::FreeSans9pt7b);
  s_frame.setTextColor(radar::kColorGrid, radar::kColorBackground);
  s_frame.setTextDatum(textdatum_t::middle_left);
  s_frame.drawString(label, 40, y);
  cardFont(1.1f, &fonts::FreeSansBold9pt7b);
  s_frame.setTextColor(value_color, radar::kColorBackground);
  s_frame.setTextDatum(textdatum_t::middle_right);
  s_frame.drawString(value, 200, y);
}

void renderCard(uint32_t now) {
  const Track* best = nullptr;
  for (int i = 0; i < config::kMaxTrackedAircraft; ++i) {
    const Track& t = s_tracks[i];
    if (!t.used || !t.visible) continue;
    if (best == nullptr || t.dist_km < best->dist_km) best = &t;
  }

  const bool miles = radar::useMiles();
  const uint16_t bg = radar::kColorBackground;
  const uint16_t white = fxColor(255, 255, 255);
  s_frame.fillScreen(bg);
  const DrawScope scope(s_frame);

  if (best == nullptr) {
    s_frame.drawCircle(radar::kCenterX, radar::kCenterY, 116, radar::kColorGrid);
    s_frame.setTextDatum(textdatum_t::middle_center);
    cardFont(1.4f, &fonts::FreeSansBold12pt7b);
    s_frame.setTextColor(white, bg);
    s_frame.drawString("No aircraft", radar::kCenterX, 100);
    char line[32];
    const float r_km = radar::fetchRadiusKm();
    if (miles) {
      snprintf(line, sizeof(line), "within %.0f mi", r_km / 1.609344f);
    } else {
      snprintf(line, sizeof(line), "within %.0f km", r_km);
    }
    cardFont(1.0f, &fonts::FreeSans9pt7b);
    s_frame.setTextColor(radar::kColorGrid, bg);
    s_frame.drawString(line, radar::kCenterX, 132);
    s_frame.drawString("Double-tap for radar", radar::kCenterX, 160);
    drawHoldHint();
    s_frame.pushSprite(0, 0);
    return;
  }

  const services::adsb::Aircraft& ac = best->ac;
  using namespace services::adsb;
  uint16_t accent = planeColor(ac);
  if ((ac.flags & kFlagEmergency) && !blinkPhaseOn(now)) accent = white;
  s_frame.drawCircle(radar::kCenterX, radar::kCenterY, 117, accent);
  s_frame.drawCircle(radar::kCenterX, radar::kCenterY, 116, accent);

  s_frame.setTextDatum(textdatum_t::middle_center);
  cardFont(0.85f, &fonts::FreeSans9pt7b);
  s_frame.setTextColor(radar::kColorGrid, bg);
  s_frame.drawString("CLOSEST", radar::kCenterX, 30);

  cardFont(1.75f, &fonts::FreeSansBold18pt7b);
  s_frame.setTextColor(accent, bg);
  s_frame.drawString(ac.callsign[0] != '\0' ? ac.callsign : ac.hex, radar::kCenterX, 58);

  cardFont(1.1f, &fonts::FreeSansBold9pt7b);
  s_frame.setTextColor(radar::kColorTagType, bg);
  s_frame.drawString(ac.type[0] != '\0' ? ac.type : "type ?", radar::kCenterX, 88);

  char v[24];
  if (ac.on_ground) {
    snprintf(v, sizeof(v), "Ground");
  } else if (ac.alt_ft == kAltUnknown) {
    snprintf(v, sizeof(v), "--");
  } else if (ac.alt_ft >= 1000) {
    snprintf(v, sizeof(v), "%ld,%03ld ft", static_cast<long>(ac.alt_ft / 1000),
             static_cast<long>(ac.alt_ft % 1000));
  } else {
    snprintf(v, sizeof(v), "%ld ft", static_cast<long>(ac.alt_ft));
  }
  cardRow("ALT", v, 114, altitudeColor(ac));

  if (ac.gs_knots <= 0.0f) {
    snprintf(v, sizeof(v), "--");
  } else if (miles) {
    snprintf(v, sizeof(v), "%d mph", static_cast<int>(lroundf(ac.gs_knots * 1.150779f)));
  } else {
    snprintf(v, sizeof(v), "%d km/h", static_cast<int>(lroundf(ac.gs_knots * 1.852f)));
  }
  cardRow("SPEED", v, 137, white);

  const bool smooth = displayFontIsSmooth();
  snprintf(v, sizeof(v), smooth ? "%03d\xC2\xB0 %s" : "%03d %s",
           static_cast<int>(lroundf(ac.track_deg)) % 360, compass8(ac.track_deg));
  cardRow("TRACK", v, 160, white);

  float dx = 0.0f, dy = 0.0f, dist = 0.0f;
  offsetKmFromCenter(best->disp_lat, best->disp_lon, &dx, &dy, &dist);
  float bearing = atan2f(dx, dy) / kFxDegToRad;
  if (bearing < 0.0f) bearing += 360.0f;
  if (miles) {
    snprintf(v, sizeof(v), "%.1f mi %s", dist / 1.609344f, compass8(bearing));
  } else {
    snprintf(v, sizeof(v), "%.1f km %s", dist, compass8(bearing));
  }
  cardRow("DIST", v, 183, white);

  const char* badge = nullptr;
  char badge_buf[20];
  if (ac.flags & kFlagEmergency) {
    if (ac.squawk == 7500 || ac.squawk == 7600 || ac.squawk == 7700) {
      snprintf(badge_buf, sizeof(badge_buf), "EMERGENCY %u", ac.squawk);
    } else {
      snprintf(badge_buf, sizeof(badge_buf), "EMERGENCY");
    }
    badge = badge_buf;
  } else if (ac.flags & kFlagMilitary) {
    badge = "MILITARY";
  } else if (ac.flags & kFlagHelicopter) {
    badge = "HELICOPTER";
  } else if (ac.on_ground) {
    badge = "ON GROUND";
  }
  if (badge != nullptr) {
    s_frame.setTextDatum(textdatum_t::middle_center);
    cardFont(0.95f, &fonts::FreeSansBold9pt7b);
    s_frame.setTextColor(accent, bg);
    s_frame.drawString(badge, radar::kCenterX, 206);
  }
  drawHoldHint();
  s_frame.pushSprite(0, 0);
}

// --- Stats pages -----------------------------------------------------------

/** Centred/aligned text that shrinks (smooth font only) until it fits max_w. */
void fittedText(const char* text, int x, int y, textdatum_t datum, int max_w, float size,
                const lgfx::GFXfont* gfx, uint16_t color, uint16_t bg) {
  for (int i = 0; i < 6; ++i) {
    cardFont(size, gfx);
    if (!displayFontIsSmooth() || s_frame.textWidth(text) <= max_w) break;
    size *= 0.9f;
  }
  s_frame.setTextDatum(datum);
  s_frame.setTextColor(color, bg);
  s_frame.drawString(text, x, y);
}

uint16_t altColorFt(int32_t ft) {
  services::adsb::Aircraft a;
  memset(&a, 0, sizeof(a));
  a.alt_ft = ft;
  return altitudeColor(a);
}

void formatCount(char* out, size_t len, uint32_t n) {
  if (n >= 1000000) snprintf(out, len, "%lu.%luM", static_cast<unsigned long>(n / 1000000),
                             static_cast<unsigned long>((n / 100000) % 10));
  else if (n >= 10000) snprintf(out, len, "%luk", static_cast<unsigned long>(n / 1000));
  else snprintf(out, len, "%lu", static_cast<unsigned long>(n));
}

void statsRow(int y, const char* label, const char* value, uint16_t value_color,
              const services::stats::Record& rec, uint32_t now) {
  constexpr int kLeft = 34, kRight = 206, kW = kRight - kLeft;
  const uint16_t bg = radar::kColorBackground;
  fittedText(label, kLeft, y, textdatum_t::middle_left, kW / 2, 0.8f,
             &fonts::FreeSans9pt7b, radar::kColorGrid, bg);
  fittedText(value, kRight, y, textdatum_t::middle_right, kW * 3 / 5, 1.0f,
             &fonts::FreeSansBold9pt7b, rec.value > 0.0f ? value_color : fxColor(110, 110, 110), bg);
  char line[40];
  if (rec.value > 0.0f) {
    char ago[16];
    services::stats::formatAgo(rec, now, ago, sizeof(ago));
    if (rec.type[0] != '\0') snprintf(line, sizeof(line), "%s %s  %s", rec.id, rec.type, ago);
    else snprintf(line, sizeof(line), "%s  %s", rec.id, ago);
  } else {
    snprintf(line, sizeof(line), "no data yet");
  }
  fittedText(line, kLeft, y + 15, textdatum_t::middle_left, kW, 0.72f, &fonts::FreeSans9pt7b,
             fxColor(150, 165, 158), bg);
}

void renderStatsConfirm(uint32_t now) {
  const uint16_t bg = radar::kColorBackground;
  const uint16_t white = fxColor(255, 255, 255);
  s_frame.fillScreen(bg);
  s_frame.drawCircle(radar::kCenterX, radar::kCenterY, 117, colorEmergency());
  s_frame.drawCircle(radar::kCenterX, radar::kCenterY, 116, colorEmergency());
  const int cx = radar::kCenterX;
  fittedText("Reset all-time", cx, 52, textdatum_t::middle_center, 170, 1.25f,
             &fonts::FreeSansBold12pt7b, colorEmergency(), bg);
  fittedText("records?", cx, 78, textdatum_t::middle_center, 170, 1.25f,
             &fonts::FreeSansBold12pt7b, colorEmergency(), bg);
  fittedText("Hold the button 3 s", cx, 112, textdatum_t::middle_center, 180, 0.95f,
             &fonts::FreeSans9pt7b, white, bg);
  fittedText("then release to erase.", cx, 130, textdatum_t::middle_center, 180, 0.95f,
             &fonts::FreeSans9pt7b, white, bg);
  const uint32_t left = config::kStatsResetConfirmMs > (now - s_reset_confirm_ms)
                            ? (config::kStatsResetConfirmMs - (now - s_reset_confirm_ms) + 999) / 1000
                            : 0;
  char line[32];
  snprintf(line, sizeof(line), "Tap to cancel (%lus)", static_cast<unsigned long>(left));
  fittedText(line, cx, 214, textdatum_t::middle_center, 150, 0.9f, &fonts::FreeSans9pt7b,
             fxColor(150, 165, 158), bg);
  drawHoldHint();
  s_frame.pushSprite(0, 0);
}

void renderStats(uint32_t now) {
  if (s_reset_confirm_ms != 0 && now - s_reset_confirm_ms > config::kStatsResetConfirmMs) {
    s_reset_confirm_ms = 0;
  }
  const DrawScope scope(s_frame);
  if (s_reset_confirm_ms != 0) {
    renderStatsConfirm(now);
    return;
  }

  const bool all = s_stats_page == 1;
  const services::stats::Set& st = all ? services::stats::allTime() : services::stats::session();
  const bool miles = radar::useMiles();
  const uint16_t bg = radar::kColorBackground;
  const uint16_t white = fxColor(255, 255, 255);
  const uint16_t accent = fxColor(90, 255, 120);
  s_frame.fillScreen(bg);
  s_frame.drawCircle(radar::kCenterX, radar::kCenterY, 117, radar::kColorGrid);

  // Title
  char title[32];
  if (all) {
    snprintf(title, sizeof(title), "ALL-TIME");
  } else {
    const uint32_t up = (now - services::stats::sessionStartMs()) / 60000UL;
    if (up >= 60) snprintf(title, sizeof(title), "POWER-ON  %luh %lum",
                           static_cast<unsigned long>(up / 60), static_cast<unsigned long>(up % 60));
    else snprintf(title, sizeof(title), "POWER-ON  %lum", static_cast<unsigned long>(up));
  }
  fittedText(title, radar::kCenterX, 21, textdatum_t::middle_center, 130, 1.0f,
             &fonts::FreeSansBold9pt7b, accent, bg);

  char v[24];
  // Altitude
  if (st.altitude.value > 0.0f) {
    const long ft = static_cast<long>(lroundf(st.altitude.value));
    snprintf(v, sizeof(v), "%ld,%03ld ft", ft / 1000, ft % 1000);
  } else snprintf(v, sizeof(v), "--");
  statsRow(46, "HIGHEST", v, altColorFt(static_cast<int32_t>(st.altitude.value)), st.altitude, now);

  // Speed
  if (st.speed.value > 0.0f) {
    if (miles) snprintf(v, sizeof(v), "%d mph", static_cast<int>(lroundf(st.speed.value * 1.150779f)));
    else snprintf(v, sizeof(v), "%d km/h", static_cast<int>(lroundf(st.speed.value * 1.852f)));
  } else snprintf(v, sizeof(v), "--");
  statsRow(81, "FASTEST", v, white, st.speed, now);

  // Closest / farthest
  auto dist = [&](float km, char* out, size_t len) {
    if (km <= 0.0f) { snprintf(out, len, "--"); return; }
    const float d = miles ? km / 1.609344f : km;
    snprintf(out, len, d < 10.0f ? "%.1f %s" : "%.0f %s", d, miles ? "mi" : "km");
  };
  dist(st.closest.value, v, sizeof(v));
  statsRow(116, "CLOSEST", v, white, st.closest, now);
  dist(st.farthest.value, v, sizeof(v));
  statsRow(151, "FARTHEST", v, white, st.farthest, now);

  // Counts
  char n1[16], n2[16], n3[16], n4[16];
  formatCount(n1, sizeof(n1), st.unique);
  fittedText(all ? "AIRCRAFT SEEN (total)" : "AIRCRAFT SEEN", 34, 188, textdatum_t::middle_left,
             120, 0.8f, &fonts::FreeSans9pt7b, radar::kColorGrid, bg);
  fittedText(n1, 206, 188, textdatum_t::middle_right, 60, 1.0f, &fonts::FreeSansBold9pt7b, white, bg);
  formatCount(n2, sizeof(n2), st.military);
  formatCount(n3, sizeof(n3), st.helicopters);
  formatCount(n4, sizeof(n4), st.emergencies);
  char c[16];
  snprintf(c, sizeof(c), "MIL %s", n2);
  fittedText(c, 68, 207, textdatum_t::middle_center, 56, 0.85f, &fonts::FreeSansBold9pt7b,
             st.military ? colorMilitary() : fxColor(110, 110, 110), bg);
  snprintf(c, sizeof(c), "HELI %s", n3);
  fittedText(c, 120, 207, textdatum_t::middle_center, 56, 0.85f, &fonts::FreeSansBold9pt7b,
             st.helicopters ? colorHelicopter() : fxColor(110, 110, 110), bg);
  snprintf(c, sizeof(c), "EMRG %s", n4);
  fittedText(c, 174, 207, textdatum_t::middle_center, 56, 0.85f, &fonts::FreeSansBold9pt7b,
             st.emergencies ? colorEmergency() : fxColor(110, 110, 110), bg);

  // Page dots
  s_frame.fillCircle(radar::kCenterX - 9, 228, 3, all ? radar::kColorGrid : accent);
  s_frame.fillCircle(radar::kCenterX + 9, 228, 3, all ? accent : radar::kColorGrid);

  drawHoldHint();
  s_frame.pushSprite(0, 0);
}

// --- Button-hold hint ------------------------------------------------------

/** While the button is held past the location threshold, explain what release does. */
void drawHoldHint() {
  if (config::kBootLocationHoldMs == 0) {
    return;
  }
  const unsigned long held = bootButtonHeldMs();
  if (held < config::kBootLocationHoldMs) {
    return;
  }
  const bool wipe_soon = held >= config::kBootResetHoldMs - 1000;
  const bool stats_reset = s_view == View::kStats && s_stats_page == 1;
  const char* release_text = !stats_reset ? "Release: set location"
                             : s_reset_confirm_ms != 0 ? "Release: CONFIRM reset"
                                                       : "Release: reset stats?";
  const uint16_t bg = fxColor(0, 0, 0);
  const uint16_t accent = wipe_soon ? colorEmergency() : fxColor(90, 255, 120);
  s_frame.fillRoundRect(30, 146, 180, 52, 8, bg);
  s_frame.drawRoundRect(30, 146, 180, 52, 8, accent);
  s_frame.setTextDatum(textdatum_t::middle_center);
  cardFont(0.95f, &fonts::FreeSansBold9pt7b);
  s_frame.setTextColor(accent, bg);
  s_frame.drawString(wipe_soon ? "Wi-Fi reset..." : release_text,
                     radar::kCenterX, 162);
  cardFont(0.8f, &fonts::FreeSans9pt7b);
  s_frame.setTextColor(fxColor(200, 200, 200), bg);
  char line[32];
  snprintf(line, sizeof(line), "Hold %lus: reset Wi-Fi", config::kBootResetHoldMs / 1000UL);
  s_frame.drawString(line, radar::kCenterX, 183);
}

// --- Frame ------------------------------------------------------------------

void renderFxFrame(uint32_t now) {
  ingestSnapshot(now);
  updateTracks(now);

  if (s_view == View::kCard) {
    renderCard(now);
    return;
  }
  if (s_view == View::kStats) {
    renderStats(now);
    return;
  }

  ensureGridCache();
  memcpy(s_frame.getBuffer(), s_grid.getBuffer(),
         static_cast<size_t>(radar::kSize) * radar::kSize * sizeof(uint16_t));
  {
    const DrawScope scope(s_frame);
    displayFontEnsureLoaded(s_frame);
    drawSweep(now);
    drawFxAircraft(now);
    drawHoldHint();
  }
  s_frame.pushSprite(0, 0);
  tft.setTextDatum(textdatum_t::top_left);
}

void logFps(uint32_t now, uint32_t busy_ms) {
  if (config::kFpsLogIntervalMs == 0) {
    return;
  }
  ++s_fps_frames;
  s_fps_busy_ms += busy_ms;
  if (s_fps_window_ms == 0) {
    s_fps_window_ms = now;
    return;
  }
  const uint32_t span = now - s_fps_window_ms;
  if (span >= config::kFpsLogIntervalMs) {
    Serial.printf("radar: %.1f fps, %lu ms/frame render+push\n",
                  s_fps_frames * 1000.0f / span,
                  static_cast<unsigned long>(s_fps_busy_ms / (s_fps_frames ? s_fps_frames : 1)));
    s_fps_window_ms = now;
    s_fps_frames = 0;
    s_fps_busy_ms = 0;
  }
}
