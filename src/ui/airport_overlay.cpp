#include "ui/airport_overlay.h"

#if PLANE_RADAR_ENHANCED_UI

#include <lgfx/v1/lgfx_fonts.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

#include "data/airports_db.h"
#include "hardware/display_font.h"
#include "services/radar_location.h"
#include "ui/radar_range.h"
#include "ui/radar_theme.h"

namespace ui::airports {
namespace {

using data::airports_db::Airport;
using data::airports_db::Runway;

constexpr float kKmPerDeg = 111.0f;
constexpr float kDegToRad = 0.01745329252f;
constexpr size_t kMaxCandidates = 192;
constexpr size_t kMaxLabels = 28;
constexpr int kLabelHeightPx = 11;
constexpr int kMarkerRadiusPx = 2;
/** Runways shorter than this on screen are replaced by a marker. */
constexpr int kMinRunwayPx = 4;
/** Small airfields appear at the two tightest presets (outer <= ~13 km). */
constexpr float kSmallMaxOuterKm = 14.0f;
/** ...and are labelled only at the tightest preset. */
constexpr float kSmallLabelMaxOuterKm = 7.0f;
constexpr size_t kMaxSmallLabels = 6;
/** Beyond kSmallMaxOuterKm, small fields still show when there are at most this many. */
constexpr size_t kSparseSmallMax = 5;
/** Medium airports without an IATA code are labelled up to this range. */
constexpr float kMediumLabelMaxOuterKm = 21.0f;

struct Rect {
  int x0, y0, x1, y1;
};

Rect s_label_rects[kMaxLabels];
size_t s_label_count = 0;

bool s_label_ready = false;
bool s_label_vlw = false;
float s_label_vlw_size = 0.4f;

uint16_t blend565(uint16_t fg, uint16_t bg, uint8_t alpha) {
  const uint32_t a = alpha;
  const uint32_t ia = 255 - a;
  const uint32_t r = (((fg >> 11) & 31) * a + ((bg >> 11) & 31) * ia) / 255;
  const uint32_t g = (((fg >> 5) & 63) * a + ((bg >> 5) & 63) * ia) / 255;
  const uint32_t b = ((fg & 31) * a + (bg & 31) * ia) / 255;
  return static_cast<uint16_t>((r << 11) | (g << 5) | b);
}

float e7ToDeg(int32_t e7) { return static_cast<float>(e7) * 1e-7f; }

struct Projector {
  float home_lat;
  float home_lon;
  float cos_lat;
  float px_per_km;

  void toKm(float lat, float lon, float* dx, float* dy) const {
    float dlon = lon - home_lon;
    if (dlon > 180.0f) dlon -= 360.0f;
    if (dlon < -180.0f) dlon += 360.0f;
    *dx = dlon * kKmPerDeg * cos_lat;
    *dy = (lat - home_lat) * kKmPerDeg;
  }
  void toScreen(float lat, float lon, int* x, int* y) const {
    float dx = 0, dy = 0;
    toKm(lat, lon, &dx, &dy);
    *x = radar::kCenterX + static_cast<int>(lroundf(dx * px_per_km));
    *y = radar::kCenterY - static_cast<int>(lroundf(dy * px_per_km));
  }
};

int distSq(int x, int y) {
  const int dx = x - radar::kCenterX;
  const int dy = y - radar::kCenterY;
  return dx * dx + dy * dy;
}

/** Clip the segment end (x1,y1) back toward (x0,y0) until it is inside the disc. */
void clipToDisc(int x0, int y0, int* x1, int* y1) {
  const int r = radar::kGridOuterRadius;
  const int r_sq = r * r;
  if (distSq(*x1, *y1) <= r_sq) return;
  const int dx = *x1 - x0;
  const int dy = *y1 - y0;
  for (float t = 1.0f; t > 0.0f; t -= 0.05f) {
    const int px = x0 + static_cast<int>(lroundf(dx * t));
    const int py = y0 + static_cast<int>(lroundf(dy * t));
    if (distSq(px, py) <= r_sq) {
      *x1 = px;
      *y1 = py;
      return;
    }
  }
  *x1 = x0;
  *y1 = y0;
}

bool segmentTouchesDisc(int x0, int y0, int x1, int y1) {
  const int r = radar::kGridOuterRadius;
  const int r_sq = r * r;
  if (distSq(x0, y0) <= r_sq || distSq(x1, y1) <= r_sq) return true;
  const float dx = static_cast<float>(x1 - x0);
  const float dy = static_cast<float>(y1 - y0);
  const float fx = static_cast<float>(x0 - radar::kCenterX);
  const float fy = static_cast<float>(y0 - radar::kCenterY);
  const float a = dx * dx + dy * dy;
  if (a < 1.0f) return false;
  const float b = 2.0f * (fx * dx + fy * dy);
  const float c = fx * fx + fy * fy - static_cast<float>(r_sq);
  const float disc = b * b - 4.0f * a * c;
  if (disc < 0.0f) return false;
  const float s = sqrtf(disc);
  const float t0 = (-b - s) / (2.0f * a);
  const float t1 = (-b + s) / (2.0f * a);
  return (t0 >= 0.0f && t0 <= 1.0f) || (t1 >= 0.0f && t1 <= 1.0f);
}

uint16_t lineColor(uint8_t type) {
  const uint16_t bg = radar::kColorBackground;
  switch (type) {
    case data::airports_db::kLarge: return radar::kColorRunway;
    case data::airports_db::kMedium: return blend565(radar::kColorRunway, bg, 150);
    default: return blend565(radar::kColorRunway, bg, 105);
  }
}

uint16_t labelColor(uint8_t type) {
  const uint16_t bg = radar::kColorBackground;
  switch (type) {
    case data::airports_db::kLarge: return radar::kColorRunwayLabel;
    case data::airports_db::kMedium: return blend565(radar::kColorRunwayLabel, bg, 165);
    default: return blend565(radar::kColorRunwayLabel, bg, 120);
  }
}

void initLabelStyle(lgfx::LGFXBase& gfx) {
  if (s_label_ready) return;
  s_label_ready = true;
  if (!displayFontIsSmooth()) {
    s_label_vlw = false;
    return;
  }
  s_label_vlw = true;
  float lo = 0.2f, hi = 1.2f;
  for (int i = 0; i < 14; ++i) {
    const float mid = (lo + hi) * 0.5f;
    gfx.setTextSize(mid);
    if (gfx.fontHeight() < kLabelHeightPx) lo = mid; else hi = mid;
  }
  s_label_vlw_size = hi;
}

void applyLabelStyle(lgfx::LGFXBase& gfx) {
  if (s_label_vlw) {
    displayFontSetSmoothSize(gfx, s_label_vlw_size);
  } else {
    displayFontSetBitmap(gfx, &fonts::FreeSans9pt7b);
  }
}

struct Candidate {
  uint16_t idx;
  uint8_t type;
  bool visible;
  int ax, ay;  // airport reference point on screen (clamped onto the ring)
};

/** Draw runway lines (or a marker). Returns true if anything was drawn. */
bool drawGeometry(lgfx::LGFXBase& gfx, const Airport& ap, const Projector& pj,
                  float outer_km, Candidate* cand) {
  const uint16_t color = lineColor(ap.type);
  int ref_x = 0, ref_y = 0;
  pj.toScreen(e7ToDeg(ap.lat_e7), e7ToDeg(ap.lon_e7), &ref_x, &ref_y);

  int longest_px = 0;
  bool drew = false;
  // At wide ranges only the longest runways matter.
  const int max_rw = outer_km > 20.0f ? 3 : ap.runway_count;
  const int n = std::min<int>(ap.runway_count, max_rw);
  for (int i = 0; i < n; ++i) {
    const Runway& rw = data::airports_db::kRunways[ap.runway_start + i];
    int x0, y0, x1, y1;
    pj.toScreen(e7ToDeg(rw.le_lat_e7), e7ToDeg(rw.le_lon_e7), &x0, &y0);
    pj.toScreen(e7ToDeg(rw.he_lat_e7), e7ToDeg(rw.he_lon_e7), &x1, &y1);
    const int len_px = static_cast<int>(
        sqrtf(static_cast<float>((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0))));
    longest_px = std::max(longest_px, len_px);
    if (len_px < kMinRunwayPx) continue;
    if (!segmentTouchesDisc(x0, y0, x1, y1)) continue;
    clipToDisc(x0, y0, &x1, &y1);
    clipToDisc(x1, y1, &x0, &y0);
    if (ap.type == data::airports_db::kLarge) {
      gfx.drawWideLine(x0, y0, x1, y1, radar::kRunwayLineHalfWidth, color);
    } else {
      gfx.drawLine(x0, y0, x1, y1, color);
    }
    drew = true;
  }

  const bool ref_inside = distSq(ref_x, ref_y) <= radar::kGridOuterRadius * radar::kGridOuterRadius;
  if (!drew && ref_inside) {
    // No runway geometry large enough to show: small ring marker at the field.
    gfx.drawCircle(ref_x, ref_y, kMarkerRadiusPx, color);
    drew = true;
  } else if (drew && longest_px < kMinRunwayPx + 2 && ref_inside) {
    gfx.drawCircle(ref_x, ref_y, kMarkerRadiusPx + 1, color);
  }
  if (!drew) return false;

  // Clamp the label anchor onto the ring.
  const int dx = ref_x - radar::kCenterX;
  const int dy = ref_y - radar::kCenterY;
  const int d2 = dx * dx + dy * dy;
  const int r = radar::kGridOuterRadius;
  if (d2 > r * r) {
    const float s = static_cast<float>(r) / sqrtf(static_cast<float>(d2));
    ref_x = radar::kCenterX + static_cast<int>(lroundf(dx * s));
    ref_y = radar::kCenterY + static_cast<int>(lroundf(dy * s));
  }
  cand->ax = ref_x;
  cand->ay = ref_y;
  return true;
}

bool rectsOverlap(const Rect& a, const Rect& b) {
  return a.x0 < b.x1 && a.x1 > b.x0 && a.y0 < b.y1 && a.y1 > b.y0;
}

bool drawLabel(lgfx::LGFXBase& gfx, const Airport& ap, int ax, int ay) {
  if (s_label_count >= kMaxLabels) return false;
  const char* text = ap.iata[0] != '\0' ? ap.iata : ap.ident;
  const int tw = gfx.textWidth(text);
  const int th = gfx.fontHeight();

  // Outward from the centre first, then the opposite side.
  const int dx = ax - radar::kCenterX;
  const int dy = ay - radar::kCenterY;
  const float len = sqrtf(static_cast<float>(dx * dx + dy * dy));
  const float ux = len < 1.0f ? 0.0f : dx / len;
  const float uy = len < 1.0f ? -1.0f : dy / len;
  const int gap = radar::kRunwayLabelGapPx + 1;

  for (int attempt = 0; attempt < 2; ++attempt) {
    const float sgn = attempt == 0 ? 1.0f : -1.0f;
    int lx = ax + static_cast<int>(lroundf(ux * gap * sgn));
    int ly = ay + static_cast<int>(lroundf(uy * gap * sgn));
    lx = std::max(tw / 2 + 2, std::min(radar::kSize - tw / 2 - 2, lx));
    const Rect r{lx - tw / 2 - 1, ly - th - 1, lx + tw / 2 + 1, ly + 1};
    bool clash = false;
    for (size_t i = 0; i < s_label_count; ++i) {
      if (rectsOverlap(r, s_label_rects[i])) { clash = true; break; }
    }
    if (clash) continue;
    gfx.fillRect(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0, radar::kColorBackground);
    gfx.setTextDatum(textdatum_t::bottom_center);
    gfx.setTextColor(labelColor(ap.type), radar::kColorBackground);
    gfx.drawString(text, lx, ly);
    s_label_rects[s_label_count++] = r;
    return true;
  }
  return false;
}

}  // namespace

void drawOverlay(lgfx::LGFXBase& gfx) {
  if (!radar::showRunways()) return;
  displayFontEnsureLoaded(gfx);

  const float outer_km = radar::rangeCurrent().outer_km;
  const float radius_km = radar::fetchRadiusKm();
  const bool allow_small = outer_km <= kSmallMaxOuterKm;

  Projector pj;
  pj.home_lat = static_cast<float>(services::location::lat());
  pj.home_lon = static_cast<float>(services::location::lon());
  pj.cos_lat = std::max(0.05f, cosf(pj.home_lat * kDegToRad));
  pj.px_per_km = static_cast<float>(radar::kGridOuterRadius) / outer_km;

  // Bounding box prefilter in 1e-7 degrees, then exact distance.
  const double dlat_deg = radius_km / kKmPerDeg;
  const double dlon_deg = radius_km / (kKmPerDeg * pj.cos_lat);
  const int64_t lat_min = static_cast<int64_t>((pj.home_lat - dlat_deg) * 1e7);
  const int64_t lat_max = static_cast<int64_t>((pj.home_lat + dlat_deg) * 1e7);

  static Candidate cands[kMaxCandidates];
  size_t n = 0;
  for (size_t i = 0; i < data::airports_db::kAirportCount && n < kMaxCandidates; ++i) {
    const Airport& ap = data::airports_db::kAirports[i];
    if (ap.lat_e7 < lat_min || ap.lat_e7 > lat_max) continue;
    double dlon = e7ToDeg(ap.lon_e7) - pj.home_lon;
    if (dlon > 180.0) dlon -= 360.0;
    if (dlon < -180.0) dlon += 360.0;
    if (fabs(dlon) > dlon_deg) continue;
    float dx = 0, dy = 0;
    pj.toKm(e7ToDeg(ap.lat_e7), e7ToDeg(ap.lon_e7), &dx, &dy);
    if (sqrtf(dx * dx + dy * dy) > radius_km) continue;
    cands[n++] = {static_cast<uint16_t>(i), ap.type, false, 0, 0};
  }
  // Small fields: always at tight ranges; at wider ranges only where the sky is
  // sparse (rural areas), so dense regions don't turn into confetti.
  if (!allow_small) {
    size_t small_n = 0;
    for (size_t i = 0; i < n; ++i) small_n += cands[i].type == data::airports_db::kSmall;
    if (small_n > kSparseSmallMax) {
      size_t w = 0;
      for (size_t i = 0; i < n; ++i) {
        if (cands[i].type != data::airports_db::kSmall) cands[w++] = cands[i];
      }
      n = w;
    }
  }
  if (n == 0) return;

  // Small first, large last, so the important fields end up on top.
  std::stable_sort(cands, cands + n,
                   [](const Candidate& a, const Candidate& b) { return a.type > b.type; });
  for (size_t i = 0; i < n; ++i) {
    cands[i].visible = drawGeometry(gfx, data::airports_db::kAirports[cands[i].idx], pj,
                                    outer_km, &cands[i]);
  }

  // Labels: large, then medium, then small.
  initLabelStyle(gfx);
  applyLabelStyle(gfx);
  s_label_count = 0;
  size_t small_labels = 0;
  for (size_t i = n; i-- > 0;) {
    const Candidate& c = cands[i];
    if (!c.visible) continue;
    const Airport& ap = data::airports_db::kAirports[c.idx];
    if (ap.type == data::airports_db::kMedium && outer_km > kMediumLabelMaxOuterKm &&
        ap.iata[0] == '\0') {
      continue;
    }
    if (ap.type == data::airports_db::kSmall) {
      if (outer_km > kSmallLabelMaxOuterKm || small_labels >= kMaxSmallLabels) continue;
    }
    if (drawLabel(gfx, ap, c.ax, c.ay) && ap.type == data::airports_db::kSmall) {
      ++small_labels;
    }
  }
}

}  // namespace ui::airports

#endif  // PLANE_RADAR_ENHANCED_UI
