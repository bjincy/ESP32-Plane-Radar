#pragma once

#include "config.h"

/** Setup screen: one QR code (S3: setup page URL; C3: join the setup AP). */
void statusScreenPortal();
#if PLANE_RADAR_BLE_SETUP
/** Location-only BLE setup screen (QR = setup URL with &m=loc). */
void statusScreenLocationSetup();
#endif
void statusScreenConnectFailed();
void statusScreenWifiReset();

/** Saved-network connect animation (call Tick until connect finishes). */
void statusScreenConnectingBegin(const char* ssid);
void statusScreenConnectingTick();
