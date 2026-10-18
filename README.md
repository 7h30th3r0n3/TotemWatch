# TotemWatch

Totem Compass firmware for the M5Stack StopWatch (ESP32-S3, 466x466 round AMOLED), ported from the Evil-Cardputer Totem feature with a glass cockpit aviation style HUD.

It speaks the Totem protocol over ESP-NOW Long Range (channel 6) to find and bear toward other totems, with a real M5Stack GPS V1.1 on Port.A for position and the IMU for heading. Full Totem scope including BLE presence.

## Files
- `TotemWatch.ino` Totem protocol, ESP-NOW, GPS, IMU, BLE, input, main loop
- `hud.ino` glass cockpit HUD
- `totem_types.h` shared types

## Build
Arduino with M5Unified, M5GFX and TinyGPSPlus. Board M5Stack StampS3, 16MB flash, partition `app3M_fat9M_16MB`, OPI PSRAM.
