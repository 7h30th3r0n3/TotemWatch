// ============================================================================
//  totem_types.h  -  definitions de types partagees
//  Dans un header inclus (apres les #include) pour que l'auto-prototypage
//  Arduino voie ces types avant les prototypes qu'il genere.
// ============================================================================
#pragma once
#include <Arduino.h>

struct TotemRxFrame {
    uint8_t  mac[6];
    int8_t   rssi;
    uint32_t receivedAt;
    uint16_t len;
    uint8_t  data[250];
};

struct TotemPeer {
    uint8_t  mac[6];
    float    lat, lon;
    int      rssi;
    int8_t   sos;
    uint8_t  cat;
    char     name[21];
    bool     bonded;
    bool     active;
    unsigned long last_seen;
    float    distance;
    float    bearing;
    uint8_t  hops;
};

struct TotemStats { uint32_t rx, relayed, bonds, meshTx, pairRx, pairTx; };

struct TotemRecent { uint16_t tail; uint32_t expires; };

struct TotemBurst { bool busy; uint8_t data[64]; size_t len; int reps; uint32_t interval; uint32_t next; };

struct TotemBleFrame { uint16_t len; uint8_t data[250]; };

enum Screen : uint8_t {
    SCR_SPLASH, SCR_MENU, SCR_SCANNER, SCR_INFO, SCR_COMPASS,
    SCR_DEMIGOD, SCR_PAIR, SCR_CAPS, SCR_BLEAPP
};
