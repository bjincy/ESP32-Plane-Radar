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
/** Double-tap action: switch between the radar and the closest-plane card. */
void radarDisplayToggleCard();
bool radarDisplayCardMode();
#endif

}  // namespace ui
