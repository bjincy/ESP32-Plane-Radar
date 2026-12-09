#pragma once

#include <LovyanGFX.hpp>

namespace ui::airports {

/**
 * Enhanced-build airport overlay (large + medium airports worldwide, small
 * airfields at the tightest ranges) drawn into the static grid, so it always
 * sits under trails, aircraft and tags. Honors the "Show airport runways"
 * setting. Data: include/data/airports_db.h (OurAirports, public domain).
 */
void drawOverlay(lgfx::LGFXBase& gfx);

}  // namespace ui::airports
