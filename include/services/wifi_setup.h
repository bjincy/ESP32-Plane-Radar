#pragma once

/** True when the next boot should show the setup screen first (after credential reset). */
bool wifiShowsSetupScreenOnBoot();
void wifiResetCredentialsAndReboot();
/** Boot flow: connect with UI, open portal only if saved creds fail. */
bool wifiSetupConnect();
/** Reconnect using saved creds; never opens the captive portal. */
bool wifiReconnect();
/** Keeps the LAN config portal alive; call every loop() iteration. */
void wifiLoop();
bool wifiBootButtonPressed();
/** GPIO + interrupt setup; call once early in setup(). */
void bootButtonInit();
/** Latched short tap (survives blocking HTTP/display work). */
bool bootButtonConsumeTap();
/** Latched 3-6 s hold (S3: re-enter BLE setup for location only). */
bool bootButtonConsumeLocationHold();
/** How long the button has been held right now (0 if released). */
unsigned long bootButtonHeldMs();
/** Call each loop iteration; triggers WiFi reset on long hold. */
void bootButtonPollLongPress();
