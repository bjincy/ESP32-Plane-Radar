#pragma once

#include "config.h"

namespace ui {

/** Draw the static sonar/radar grid (black disc, green overlay, labels). */
void radarDisplayDraw();

/** Redraw aircraft only (blits cached grid; no full-screen clear). */
void radarDisplayRefreshAircraft();

#if PLANE_RADAR_ENHANCED_UI
/** Enhanced view: render the next frame if due (~30 fps). Call every loop(). */
void radarDisplayTick();
/** Double-tap action: cycle radar -> closest-plane card -> stats -> radar. */
void radarDisplayCycleView();
const char* radarDisplayViewName();
/** Single tap: on the stats view switches page / cancels the reset prompt.
 *  Returns false when the tap should change the range instead. */
bool radarDisplayHandleTap();
/** 3-6 s hold: on the all-time stats page arms / confirms "reset all-time".
 *  Returns false when the hold should start BLE location setup instead. */
bool radarDisplayHandleLongHold();
#endif

}  // namespace ui
