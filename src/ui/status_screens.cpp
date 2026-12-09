#include "ui/status_screens.h"

#include <lgfx/v1/lgfx_fonts.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstddef>
#include <cstring>

#include "config.h"
#include "hardware/display.h"
#include "hardware/display_font.h"
#include "services/ble_setup.h"

namespace {

constexpr int kLineGap = 6;
const int kCenterX = config::kDisplayWidth / 2;
const int kCenterY = config::kDisplayHeight / 2;

constexpr int kSpinnerDotCount = 10;
constexpr int kSpinnerRadius = 113;
constexpr int kSpinnerDotRadius = 2;
constexpr int kSpinnerEraseRadius = 4;
constexpr float kSpinnerStepDeg = 6.0f;

struct SpinnerDot {
  int x = 0;
  int y = 0;
  bool drawn = false;
};

char s_connecting_ssid[33];
char s_ssid_line[33];
constexpr int kConnectingTextMaxWidthPx = 220;
float s_spinner_angle_deg = -90.0f;
SpinnerDot s_spinner_dots[kSpinnerDotCount];
bool s_connecting_text_drawn = false;

constexpr auto& kGfxTitle = fonts::FreeSans18pt7b;
constexpr auto& kGfxBody = fonts::FreeSans12pt7b;
constexpr auto& kGfxDetail = fonts::Font2;
constexpr auto& kPortalGfxTitle = fonts::FreeSansBold18pt7b;
constexpr auto& kPortalGfxBody = fonts::FreeSansBold12pt7b;
constexpr auto& kConnectingGfxDetail = fonts::FreeSans9pt7b;

struct TextLine {
  const char* text;
  float vlw_size;
  const lgfx::GFXfont* gfx_font;
};

int lineHeightGfx(const lgfx::GFXfont* font) {
  displayFontSetBitmap(tft, font);
  return tft.fontHeight();
}

int lineHeightVlw(float size) {
  displayFontSetSmoothSize(tft, size);
  return tft.fontHeight();
}

void applyLineStyle(const TextLine& line) {
  if (displayFontIsSmooth()) {
    displayFontSetSmoothSize(tft, line.vlw_size);
  } else {
    displayFontSetBitmap(tft, line.gfx_font);
  }
}

void drawTextBlock(uint16_t bg, uint16_t fg, const TextLine* lines, size_t count) {
  tft.fillScreen(bg);
  tft.setTextColor(fg, bg);
  tft.setTextDatum(textdatum_t::middle_center);

  int total_h = 0;
  for (size_t i = 0; i < count; ++i) {
    if (displayFontIsSmooth()) {
      total_h += lineHeightVlw(lines[i].vlw_size);
    } else {
      total_h += lineHeightGfx(lines[i].gfx_font);
    }
    if (i + 1 < count) {
      total_h += kLineGap;
    }
  }

  int y = (config::kDisplayHeight - total_h) / 2;
  for (size_t i = 0; i < count; ++i) {
    applyLineStyle(lines[i]);
    const int h =
        displayFontIsSmooth() ? lineHeightVlw(lines[i].vlw_size)
                              : lineHeightGfx(lines[i].gfx_font);
    tft.drawString(lines[i].text, kCenterX, y + h / 2);
    y += h + kLineGap;
  }
}

constexpr float kConnectingDetailVlw = 0.92f;

void applyConnectingDetailStyle() {
  if (displayFontIsSmooth()) {
    displayFontSetSmoothSize(tft, kConnectingDetailVlw);
  } else {
    displayFontSetBitmap(tft, &kConnectingGfxDetail);
  }
}

/** SSID on one line; truncate with … if wider than kConnectingTextMaxWidthPx. */
void fitSsidLine() {
  strncpy(s_ssid_line, s_connecting_ssid, sizeof(s_ssid_line) - 1);
  s_ssid_line[sizeof(s_ssid_line) - 1] = '\0';
  applyConnectingDetailStyle();
  if (tft.textWidth(s_ssid_line) <= kConnectingTextMaxWidthPx) {
    return;
  }
  const size_t len = strlen(s_connecting_ssid);
  for (size_t n = len; n > 0; --n) {
    snprintf(s_ssid_line, sizeof(s_ssid_line), "%.*s…", static_cast<int>(n),
             s_connecting_ssid);
    if (tft.textWidth(s_ssid_line) <= kConnectingTextMaxWidthPx) {
      return;
    }
  }
  strncpy(s_ssid_line, "…", sizeof(s_ssid_line) - 1);
  s_ssid_line[sizeof(s_ssid_line) - 1] = '\0';
}

void drawConnectingText() {
  tft.fillScreen(config::kColorBlack);

  tft.setTextDatum(textdatum_t::middle_center);
  tft.setTextColor(config::kTextOnBlack, config::kColorBlack);

  applyConnectingDetailStyle();
  const int detail_h = tft.fontHeight();
  const int total_h = detail_h * 2 + kLineGap;
  const int block_top = (config::kDisplayHeight - total_h) / 2;
  constexpr int kPanelPadY = 8;
  tft.fillRect(kCenterX - kConnectingTextMaxWidthPx / 2, block_top - kPanelPadY,
               kConnectingTextMaxWidthPx, total_h + kPanelPadY * 2, config::kColorBlack);

  int y = block_top;
  tft.drawString("Connecting to", kCenterX, y + detail_h / 2);
  y += detail_h + kLineGap;
  tft.drawString(s_ssid_line, kCenterX, y + detail_h / 2);

  s_connecting_text_drawn = true;
}

void eraseSpinnerDots() {
  for (int i = 0; i < kSpinnerDotCount; ++i) {
    if (!s_spinner_dots[i].drawn) {
      continue;
    }
    tft.fillCircle(s_spinner_dots[i].x, s_spinner_dots[i].y, kSpinnerEraseRadius,
                   config::kColorBlack);
    s_spinner_dots[i].drawn = false;
  }
}

void drawSpinnerDots() {
  constexpr float kDegToRad = 0.01745329252f;
  const float head_rad = s_spinner_angle_deg * kDegToRad;

  for (int i = 0; i < kSpinnerDotCount; ++i) {
    const float a = head_rad - static_cast<float>(i) * (6.283185307f / kSpinnerDotCount);
    const int x = kCenterX + static_cast<int>(std::lround(std::cos(a) * kSpinnerRadius));
    const int y = kCenterY + static_cast<int>(std::lround(std::sin(a) * kSpinnerRadius));

    const int fade = 255 - i * 22;
    const uint16_t color = tft.color565(0, fade, 0);
    tft.fillSmoothCircle(x, y, kSpinnerDotRadius, color);

    s_spinner_dots[i].x = x;
    s_spinner_dots[i].y = y;
    s_spinner_dots[i].drawn = true;
  }
}

}  // namespace

void statusScreenConnectingBegin(const char* ssid) {
  const char* name = (ssid != nullptr && ssid[0] != '\0') ? ssid : "network";
  strncpy(s_connecting_ssid, name, sizeof(s_connecting_ssid) - 1);
  s_connecting_ssid[sizeof(s_connecting_ssid) - 1] = '\0';
  fitSsidLine();
  s_spinner_angle_deg = -90.0f;
  for (auto& dot : s_spinner_dots) {
    dot.drawn = false;
  }
  s_connecting_text_drawn = false;
  drawConnectingText();
  drawSpinnerDots();
}

void statusScreenConnectingTick() {
  if (!s_connecting_text_drawn) {
    drawConnectingText();
  }
  eraseSpinnerDots();
  s_spinner_angle_deg += kSpinnerStepDeg;
  if (s_spinner_angle_deg >= 270.0f) {
    s_spinner_angle_deg -= 360.0f;
  }
  drawSpinnerDots();
}

// --- Setup screens: one static QR code ------------------------------------
// Layout on the 240x240 round panel: a 148x148 white card holding the QR code
// (4 px modules up to version 4 = 33 modules), then a label and a small
// fallback line. Text is shrunk until it fits the circle's chord at its row.
namespace {

constexpr int kQrBoxSize = 148;
constexpr int kQrBoxX = (config::kDisplayWidth - kQrBoxSize) / 2;  // 46
constexpr int kQrBoxY = 26;
constexpr int kQrCodeSize = 140;  // qrcode() area; leftover is white margin
constexpr int kQrLabelY = 190;
constexpr int kQrDetailY = 211;

char s_qr_payload[192];

/** Escape \ ; , : " for the WIFI: QR payload (ZXing / Wi-Fi Alliance syntax). */
void appendEscaped(char* out, size_t out_len, const char* in) {
  size_t n = strlen(out);
  for (; *in != '\0' && n + 2 < out_len; ++in) {
    if (*in == '\\' || *in == ';' || *in == ',' || *in == ':' || *in == '"') {
      out[n++] = '\\';
    }
    out[n++] = *in;
  }
  out[n] = '\0';
}

/** Width of the visible circle at row y (minus a small margin). */
int chordWidthAt(int y) {
  const int r = config::kDisplayWidth / 2;
  const int dy = y - kCenterY;
  if (dy * dy >= r * r) return 0;
  return 2 * static_cast<int>(sqrtf(static_cast<float>(r * r - dy * dy))) - 8;
}

/** Draw centred text, shrinking the font until it fits the circle. */
void drawFittedLine(const char* text, int y, float vlw_size,
                    const lgfx::GFXfont* gfx) {
  const bool smooth = displayFontIsSmooth() && displayFontEnsureLoaded(tft);
  float size = vlw_size;
  for (int i = 0; i < 8; ++i) {
    if (smooth) {
      displayFontSetSmoothSize(tft, size);
    } else {
      displayFontSetBitmap(tft, gfx);
    }
    const int half_h = tft.fontHeight() / 2;
    const int w = std::min(chordWidthAt(y - half_h), chordWidthAt(y + half_h));
    if (!smooth || tft.textWidth(text) <= w) break;
    size *= 0.9f;
  }
  tft.drawString(text, kCenterX, y);
}

void drawQrScreen(const char* payload, const char* label, const char* detail) {
  const uint16_t bg = config::kColorYellow;
  const uint16_t fg = config::kTextOnYellow;
  tft.fillScreen(bg);
  tft.fillRect(kQrBoxX, kQrBoxY, kQrBoxSize, kQrBoxSize, TFT_WHITE);
  const int inset = (kQrBoxSize - kQrCodeSize) / 2;
  tft.qrcode(payload, kQrBoxX + inset, kQrBoxY + inset, kQrCodeSize, 1);

  tft.setTextDatum(textdatum_t::middle_center);
  tft.setTextColor(fg, bg);
  drawFittedLine(label, kQrLabelY, 1.0f, &fonts::FreeSansBold9pt7b);
  drawFittedLine(detail, kQrDetailY, 0.8f, &fonts::FreeSans9pt7b);
  Serial.printf("Setup QR: \"%s\"\n", payload);
}

#if PLANE_RADAR_BLE_SETUP
/** Setup page URL + ?d=<BLE name> (+ &m=loc for location-only mode). */
void buildSetupUrl(bool location_only) {
  const char* sep = strchr(config::kSetupUrl, '?') != nullptr ? "&" : "?";
  snprintf(s_qr_payload, sizeof(s_qr_payload), "%s%sd=%s%s", config::kSetupUrl, sep,
           services::ble_setup::deviceName(), location_only ? "&m=loc" : "");
}
#endif

}  // namespace

void statusScreenPortal() {
#if PLANE_RADAR_BLE_SETUP
  buildSetupUrl(false);
  char detail[48];
  snprintf(detail, sizeof(detail), "or Wi-Fi: %s", config::kPortalApName);
  drawQrScreen(s_qr_payload, "Scan to set up", detail);
#else
  // C3: captive portal only — QR joins the setup AP, then the portal pops up.
  s_qr_payload[0] = '\0';
  const bool has_pw = config::kPortalApPassword[0] != '\0';
  strncat(s_qr_payload, has_pw ? "WIFI:T:WPA;S:" : "WIFI:T:nopass;S:",
          sizeof(s_qr_payload) - 1);
  appendEscaped(s_qr_payload, sizeof(s_qr_payload), config::kPortalApName);
  if (has_pw) {
    strncat(s_qr_payload, ";P:", sizeof(s_qr_payload) - strlen(s_qr_payload) - 1);
    appendEscaped(s_qr_payload, sizeof(s_qr_payload), config::kPortalApPassword);
  }
  strncat(s_qr_payload, ";;", sizeof(s_qr_payload) - strlen(s_qr_payload) - 1);
  char detail[48];
  snprintf(detail, sizeof(detail), "then open %s", config::kPortalIp);
  drawQrScreen(s_qr_payload, "Scan to join Wi-Fi", detail);
#endif
}

#if PLANE_RADAR_BLE_SETUP
void statusScreenLocationSetup() {
  buildSetupUrl(true);
  drawQrScreen(s_qr_payload, "Scan to set location", "Tap button to cancel");
}
#endif

void statusScreenConnectFailed() {
  char hold_line[24];
  snprintf(hold_line, sizeof(hold_line), "Hold %s %lu sec", config::kButtonName,
           config::kBootResetHoldMs / 1000UL);
  const TextLine lines[] = {
      {"Could not connect", 1.15f, &kGfxTitle},
      {"Check Wi-Fi password", 1.0f, &kGfxBody},
      {"and signal strength.", 1.0f, &kGfxBody},
      {hold_line, 1.0f, &kGfxBody},
      {"to reset Wi-Fi", 1.0f, &kGfxBody},
  };
  drawTextBlock(config::kColorYellow, config::kTextOnYellow, lines,
                sizeof(lines) / sizeof(lines[0]));
}

void statusScreenWifiReset() {
  const TextLine lines[] = {
      {"Wi-Fi reset", 1.15f, &kPortalGfxTitle},
      {"Restarting...", 1.05f, &kPortalGfxBody},
  };
  drawTextBlock(config::kColorYellow, config::kTextOnYellow, lines,
                sizeof(lines) / sizeof(lines[0]));
}
