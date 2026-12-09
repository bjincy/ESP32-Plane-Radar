#pragma once

#include "config.h"

#if PLANE_RADAR_ENHANCED_UI

#include <cstddef>
#include <cstdint>

#include "services/adsb_client.h"

/**
 * Traffic records, "since power-on" (RAM) and "all-time" (NVS, namespace
 * "stats"). Runs entirely on the render task (core 1); no locking.
 *
 * Flash protection: the all-time set is written only when a record changed,
 * batched, and at most once per kStatsSaveIntervalMs.
 */
namespace services::stats {

struct Record {
  float value = 0.0f;   // ft, knots or km depending on the record; 0 = none
  char id[9] = "";      // callsign, else ICAO hex
  char type[5] = "";    // aircraft type code (t)
  uint32_t epoch = 0;   // UTC seconds when set (0 = unknown)
  uint32_t ms = 0;      // millis() when set this boot (0 = loaded from flash)
};

struct Set {
  Record altitude;   // highest (ft)
  Record speed;      // fastest ground speed (knots)
  Record closest;    // closest approach to home (km)
  Record farthest;   // farthest plane seen from home (km)
  uint32_t unique = 0;      // aircraft seen (session: distinct; all-time: sum of sessions)
  uint32_t military = 0;
  uint32_t helicopters = 0;
  uint32_t emergencies = 0;
};

void init();
/** Per ADS-B fix: altitude, speed, unique/military/heli/emergency counting. */
void observe(const services::adsb::Aircraft& ac, uint32_t now_ms);
/** Per frame, for a plane currently listed by the feed: distance records. */
void observeDistance(const services::adsb::Aircraft& ac, float dist_km, uint32_t now_ms);
/** Call often: starts SNTP once Wi-Fi is up and flushes dirty records (rate-limited). */
void tick(uint32_t now_ms);

const Set& session();
const Set& allTime();
uint32_t sessionStartMs();
/** Wipe all-time records and counts (RAM + NVS). Session set is untouched. */
void resetAllTime();
/** True once the wall clock is set (SNTP). */
bool timeValid();
/** Human age of a record: "12m ago", "3d ago", or "--" when unknown. */
void formatAgo(const Record& r, uint32_t now_ms, char* out, size_t len);

}  // namespace services::stats

#endif  // PLANE_RADAR_ENHANCED_UI
