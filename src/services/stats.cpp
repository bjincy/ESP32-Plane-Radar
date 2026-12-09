#include "services/stats.h"

#if PLANE_RADAR_ENHANCED_UI

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <esp_heap_caps.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <type_traits>

#include "services/radar_location.h"

namespace services::stats {

namespace {

constexpr char kNamespace[] = "stats";
constexpr char kKey[] = "all";
constexpr uint32_t kMagic = 0x52445354;  // "RDST"
constexpr uint16_t kVersion = 1;
constexpr time_t kMinValidEpoch = 1700000000;  // Nov 2023

// Plausibility limits: ADS-B occasionally reports garbage.
constexpr int32_t kMaxPlausibleAltFt = 60000;
constexpr float kMaxPlausibleKnots = 1000.0f;
/** All-time distance records are discarded when home moves farther than this. */
constexpr float kHomeMovedKm = 5.0f;

/** Open-addressing set of hex codes seen this boot, in PSRAM. */
constexpr size_t kSeenSlots = 8192;                  // power of two
constexpr size_t kSeenMaxLoad = kSeenSlots * 3 / 4;  // stop inserting beyond this
constexpr uint32_t kEmpty = 0xFFFFFFFFu;
constexpr uint32_t kFlagBitMil = 1u << 24;
constexpr uint32_t kFlagBitHeli = 1u << 25;
constexpr uint32_t kFlagBitEmerg = 1u << 26;
constexpr uint32_t kHexMask = 0x00FFFFFFu;

struct Persisted {
  uint32_t magic;
  uint16_t version;
  uint16_t size;
  int32_t home_lat_e4;
  int32_t home_lon_e4;
  Set set;
};

static_assert(std::is_trivially_copyable<Persisted>::value, "stored as a raw blob");

Set s_session;
Set s_all;
uint32_t* s_seen = nullptr;
size_t s_seen_used = 0;
uint32_t s_start_ms = 0;
bool s_inited = false;

bool s_dirty = false;        // a record / rare counter changed
bool s_dirty_counts = false; // only the unique-aircraft counter changed
uint32_t s_last_save_ms = 0;
bool s_sntp_started = false;

float s_home_lat = 0.0f;
float s_home_lon = 0.0f;
bool s_home_known = false;

uint32_t nowEpoch() {
  const time_t t = time(nullptr);
  return t >= kMinValidEpoch ? static_cast<uint32_t>(t) : 0;
}

bool parseHex(const char* hex, uint32_t* out) {
  if (hex == nullptr) return false;
  if (*hex == '~') ++hex;  // TIS-B / non-ICAO addresses
  if (*hex == '\0') return false;
  char* end = nullptr;
  const unsigned long v = strtoul(hex, &end, 16);
  if (end == hex || *end != '\0') return false;
  *out = static_cast<uint32_t>(v) & kHexMask;
  return true;
}

/** Returns the slot for `key`, claiming it if new. nullptr when the table is full. */
uint32_t* seenSlot(uint32_t key, bool* is_new) {
  size_t i = (key * 2654435761u) & (kSeenSlots - 1);
  for (size_t probe = 0; probe < kSeenSlots; ++probe) {
    uint32_t& e = s_seen[i];
    if (e == kEmpty) {
      if (s_seen_used >= kSeenMaxLoad) return nullptr;
      e = key;
      ++s_seen_used;
      *is_new = true;
      return &e;
    }
    if ((e & kHexMask) == key) {
      *is_new = false;
      return &e;
    }
    i = (i + 1) & (kSeenSlots - 1);
  }
  return nullptr;
}

void fill(Record* r, float value, const services::adsb::Aircraft& ac, uint32_t now_ms) {
  r->value = value;
  snprintf(r->id, sizeof(r->id), "%s", ac.callsign[0] != '\0' ? ac.callsign : ac.hex);
  snprintf(r->type, sizeof(r->type), "%s", ac.type);
  r->epoch = nowEpoch();
  r->ms = now_ms != 0 ? now_ms : 1;
}

/** Offer `value` to both sets; `higher` = bigger wins, otherwise smaller wins. */
void offer(Record Set::*field, float value, bool higher, const services::adsb::Aircraft& ac,
           uint32_t now_ms) {
  Record& s = s_session.*field;
  if (s.value <= 0.0f || (higher ? value > s.value : value < s.value)) {
    fill(&s, value, ac, now_ms);
  }
  Record& a = s_all.*field;
  if (a.value <= 0.0f || (higher ? value > a.value : value < a.value)) {
    fill(&a, value, ac, now_ms);
    s_dirty = true;
  }
}

void load() {
  Persisted p;
  Preferences prefs;
  if (!prefs.begin(kNamespace, true)) return;
  const size_t n = prefs.getBytes(kKey, &p, sizeof(p));
  prefs.end();
  if (n != sizeof(p) || p.magic != kMagic || p.version != kVersion || p.size != sizeof(p)) {
    return;
  }
  s_all = p.set;
  for (Record* r : {&s_all.altitude, &s_all.speed, &s_all.closest, &s_all.farthest}) {
    r->ms = 0;
    r->id[sizeof(r->id) - 1] = '\0';
    r->type[sizeof(r->type) - 1] = '\0';
  }
  s_home_lat = static_cast<float>(p.home_lat_e4) * 1e-4f;
  s_home_lon = static_cast<float>(p.home_lon_e4) * 1e-4f;
  s_home_known = true;
}

void save(uint32_t now_ms) {
  Persisted p = {};
  p.magic = kMagic;
  p.version = kVersion;
  p.size = sizeof(p);
  p.home_lat_e4 = static_cast<int32_t>(lroundf(s_home_lat * 1e4f));
  p.home_lon_e4 = static_cast<int32_t>(lroundf(s_home_lon * 1e4f));
  p.set = s_all;
  Preferences prefs;
  if (prefs.begin(kNamespace, false)) {
    prefs.putBytes(kKey, &p, sizeof(p));
    prefs.end();
    Serial.println("stats: all-time records saved");
  }
  s_dirty = false;
  s_dirty_counts = false;
  s_last_save_ms = now_ms;
}

/** Distance records only make sense for one home; reset them when it moves. */
void checkHome() {
  const float lat = static_cast<float>(services::location::lat());
  const float lon = static_cast<float>(services::location::lon());
  if (!s_home_known) {
    s_home_lat = lat;
    s_home_lon = lon;
    s_home_known = true;
    s_dirty = true;
    return;
  }
  const float dy = (lat - s_home_lat) * 111.0f;
  const float dx = (lon - s_home_lon) * 111.0f * cosf(lat * 0.01745329252f);
  if (sqrtf(dx * dx + dy * dy) > kHomeMovedKm) {
    Serial.println("stats: home moved, clearing distance records");
    s_all.closest = Record();
    s_all.farthest = Record();
    s_session.closest = Record();
    s_session.farthest = Record();
    s_home_lat = lat;
    s_home_lon = lon;
    s_dirty = true;
  }
}

}  // namespace

void init() {
  if (s_inited) return;
  s_inited = true;
  s_start_ms = millis();
  s_seen = static_cast<uint32_t*>(
      heap_caps_malloc(kSeenSlots * sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
  if (s_seen == nullptr) {
    s_seen = static_cast<uint32_t*>(malloc(kSeenSlots * sizeof(uint32_t)));
  }
  if (s_seen != nullptr) {
    memset(s_seen, 0xFF, kSeenSlots * sizeof(uint32_t));
  }
  load();
  checkHome();
  Serial.printf("stats: loaded all-time (alt %.0f ft, %lu seen)\n", s_all.altitude.value,
                static_cast<unsigned long>(s_all.unique));
}

void observe(const services::adsb::Aircraft& ac, uint32_t now_ms) {
  if (!s_inited) init();
  checkHome();

  uint32_t key = 0;
  if (s_seen != nullptr && parseHex(ac.hex, &key)) {
    bool is_new = false;
    uint32_t* slot = seenSlot(key, &is_new);
    if (slot != nullptr) {
      if (is_new) {
        ++s_session.unique;
        ++s_all.unique;
        s_dirty_counts = true;
      }
      using namespace services::adsb;
      auto count = [&](uint8_t flag, uint32_t bit, uint32_t Set::*counter) {
        if ((ac.flags & flag) != 0 && (*slot & bit) == 0) {
          *slot |= bit;
          ++(s_session.*counter);
          ++(s_all.*counter);
          s_dirty = true;
        }
      };
      count(kFlagMilitary, kFlagBitMil, &Set::military);
      count(kFlagHelicopter, kFlagBitHeli, &Set::helicopters);
      count(kFlagEmergency, kFlagBitEmerg, &Set::emergencies);
    }
  }

  if (!ac.on_ground) {
    if (ac.alt_ft != services::adsb::kAltUnknown && ac.alt_ft > 0 &&
        ac.alt_ft <= kMaxPlausibleAltFt) {
      offer(&Set::altitude, static_cast<float>(ac.alt_ft), true, ac, now_ms);
    }
    if (ac.gs_knots > 0.0f && ac.gs_knots <= kMaxPlausibleKnots) {
      offer(&Set::speed, ac.gs_knots, true, ac, now_ms);
    }
  }
}

void observeDistance(const services::adsb::Aircraft& ac, float dist_km, uint32_t now_ms) {
  if (!s_inited) init();
  if (!(dist_km >= 0.0f) || dist_km > 1000.0f) return;
  offer(&Set::closest, dist_km > 0.001f ? dist_km : 0.001f, false, ac, now_ms);
  if (dist_km > 0.0f) {
    offer(&Set::farthest, dist_km, true, ac, now_ms);
  }
}

void tick(uint32_t now_ms) {
  if (!s_inited) init();
  if (!s_sntp_started && WiFi.status() == WL_CONNECTED) {
    configTime(0, 0, "pool.ntp.org", "time.nist.gov");
    s_sntp_started = true;
  }
  // Records (and rare military/heli/emergency counts) flush within a minute;
  // the busy unique-aircraft counter alone only every kStatsCountSaveIntervalMs.
  const uint32_t since = now_ms - s_last_save_ms;
  if ((s_dirty && since >= config::kStatsSaveIntervalMs) ||
      (s_dirty_counts && since >= config::kStatsCountSaveIntervalMs)) {
    save(now_ms);
  }
}

const Set& session() { return s_session; }
const Set& allTime() { return s_all; }
uint32_t sessionStartMs() { return s_start_ms; }

void resetAllTime() {
  s_all = Set();
  s_home_lat = static_cast<float>(services::location::lat());
  s_home_lon = static_cast<float>(services::location::lon());
  s_home_known = true;
  Preferences prefs;
  if (prefs.begin(kNamespace, false)) {
    prefs.remove(kKey);
    prefs.end();
  }
  s_dirty = false;
  s_dirty_counts = false;
  s_last_save_ms = millis();
  Serial.println("stats: all-time records reset");
}

bool timeValid() { return nowEpoch() != 0; }

void formatAgo(const Record& r, uint32_t now_ms, char* out, size_t len) {
  int64_t secs = -1;
  const uint32_t epoch_now = nowEpoch();
  if (r.epoch != 0 && epoch_now != 0 && epoch_now >= r.epoch) {
    secs = static_cast<int64_t>(epoch_now - r.epoch);
  } else if (r.ms != 0) {
    secs = static_cast<int64_t>((now_ms - r.ms) / 1000UL);
  }
  if (secs < 0) {
    snprintf(out, len, "--");
  } else if (secs < 60) {
    snprintf(out, len, "%llds ago", static_cast<long long>(secs));
  } else if (secs < 3600) {
    snprintf(out, len, "%lldm ago", static_cast<long long>(secs / 60));
  } else if (secs < 48 * 3600) {
    snprintf(out, len, "%lldh ago", static_cast<long long>(secs / 3600));
  } else if (secs < 60LL * 86400) {
    snprintf(out, len, "%lldd ago", static_cast<long long>(secs / 86400));
  } else {
    snprintf(out, len, "%lldmo ago", static_cast<long long>(secs / (30LL * 86400)));
  }
}

}  // namespace services::stats

#endif  // PLANE_RADAR_ENHANCED_UI
