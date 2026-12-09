#pragma once

#include <cstddef>
#include <climits>
#include <cstdint>

namespace services::adsb {

struct Aircraft {
  float lat;
  float lon;
  float nose_deg;
  float track_deg;
  float gs_knots;
  /** Age of the position fix at fetch time (ms), from the feed's seen_pos.
   *  Added to the elapsed time when dead-reckoning so the drawn position
   *  reflects the estimated current location, not the already-stale fix. */
  uint32_t pos_age_ms;
  char callsign[9];
  char type[5];
  char alt[12];
  /** ICAO 24-bit address as hex ("4ca7b4"); stable key for tracking. */
  char hex[8];
  /** Barometric (else geometric) altitude in ft; kAltUnknown if absent. */
  int32_t alt_ft;
  bool on_ground;
  /** kFlag* bits below. */
  uint8_t flags;
  /** Mode A squawk as its 4 digits in decimal (7700), 0 if absent. */
  uint16_t squawk;
};

constexpr int32_t kAltUnknown = INT32_MIN;
/** adsb.fi dbFlags bit 0 (value 1). */
constexpr uint8_t kFlagMilitary = 0x01;
/** Emitter category A7 (rotorcraft). */
constexpr uint8_t kFlagHelicopter = 0x02;
/** Squawk 7500/7600/7700 or an ADS-B `emergency` state other than none. */
constexpr uint8_t kFlagEmergency = 0x04;

constexpr size_t kMaxAircraft = 64;

/** Create the internal lock. Call once before any fetch/snapshot. */
void init();

/**
 * Copy the current aircraft into `out` (up to `max_out`) and report the fetch
 * timestamp, all under a lock — safe to call from a different thread than the
 * one running fetchUpdate(). Returns the number copied.
 */
size_t snapshotAircraft(Aircraft* out, size_t max_out,
                        unsigned long* out_last_update_ms);

size_t aircraftCount();
const Aircraft* aircraftList();

/**
 * millis() timestamp of the last successful fetch (0 before the first). The
 * stored lat/lon are the values as of this time; callers can dead-reckon
 * newer positions from track_deg/gs_knots and the elapsed time.
 */
unsigned long lastUpdateMs();

/** Hook invoked during long HTTP I/O (e.g. wifiLoop). Optional. */
using PollFn = void (*)();
void setPollFn(PollFn fn);

/** Fetch aircraft within fetch_radius_km of center_lat/lon from adsb.fi. */
bool fetchUpdate(double center_lat, double center_lon, float fetch_radius_km);

}  // namespace services::adsb
