// ============================================================================
//  TotemWatch  -  Totem Compass dedie pour M5Stack StopWatch (M5-C152)
//  ESP32-S3R8 / AMOLED rond 466x466 CO5300 / tactile CST820B / IMU BMI270
//  GPS M5Stack V1.1 (AT6668) sur Port.A (Grove) en UART 115200/9600 (autodetect)
//
//  Protocole Totem porte depuis Evil-Cardputer v1.5.6 (ESP-NOW Long-Range
//  canal 6, magic A774). Scope complet : position GPS, mesh 5 hops,
//  pairing/bonding (NVS), smart-group/demigod, capabilities, impersonation
//  BLE de l'app mobile Totem. LoRa SX1262 retire (absent sur la StopWatch).
//
//  UI : glass-cockpit HUD, rendu plein ecran sur sprite 16bpp en PSRAM.
//  Rev. 2 : correctifs post-audit (voir CHANGELOG en bas).
// ============================================================================

#include <M5Unified.h>
#include <TinyGPSPlus.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <Preferences.h>
#include <freertos/queue.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <math.h>
#include <stdarg.h>
#include "totem_types.h"

// constantes geo/anges partagees
static const float DEG2RAD = 0.017453292f, RAD2DEG = 57.29578f, EARTH_R_M = 6371000.0f;

// ───────────────────────── GPS (Port.A Grove) ─────────────────────────
#define GPS_RX_PIN   10      // MCU RX  <- GPS TX  (autodetect peut inverser)
#define GPS_TX_PIN   11
#define GPS_BAUD     115200  // defaut V1.1 (AT6558 ancien = 9600) - autodetect gere les deux
#define GPS_STALE_MS 5000    // au-dela, le fix est considere perime

HardwareSerial GPSSerial(1);
TinyGPSPlus    gps;
int      gps_rx_pin  = GPS_RX_PIN;
uint32_t gps_baud    = GPS_BAUD;
volatile uint32_t gps_rx_bytes = 0;

// fix vivant = valide ET recent (TinyGPS latche isValid() a vie sinon)
static inline bool gpsFixLive() { return gps.location.isValid() && gps.location.age() < GPS_STALE_MS; }

// ───────────────────────── Totem defines/consts ───────────────────────
#define TOTEM_NAME_MAX 20
char totem_device_name[TOTEM_NAME_MAX + 1] = "TotemWatch";

#define TOTEM_MAX_PEERS 32
#define TOTEM_PEER_TIMEOUT 60000
#define TOTEM_TX_INTERVAL 800
#define TOTEM_CHANNEL 6
#define TOTEM_PAIR_SECS 60
#define TOTEM_BONDING_RSSI -55
#define TOTEM_MESH_TX_MS 6000
#define TOTEM_MESH_HOPS 5
#define TOTEM_EXT_CATEGORY   0x7E
#define TOTEM_EXT_ACK        1
#define TOTEM_EXT_CAP_QUERY  3
#define TOTEM_EXT_CAP_REPORT 4
#define TOTEM_ACK_STARTED    2
#define TOTEM_DG_RSSI_MIN    (-100)
#define TOTEM_DG_FIND_SECS   15
#define TOTEM_DG_DELAY_SEC   6
#define TOTEM_SMART_GROUP_RSSI (-60)
#define TOTEM_CAP_FIND_ACK     (1UL << 0)
#define TOTEM_CAP_PAIRING      (1UL << 3)
#define TOTEM_CAP_SMART_GROUP  (1UL << 5)
#define TOTEM_LOCAL_CAPS (TOTEM_CAP_FIND_ACK|TOTEM_CAP_PAIRING|TOTEM_CAP_SMART_GROUP)
#define TOTEM_FLASH_MAX_S 30     // cap anti-takeover du find-flash
#define TOTEM_RECENT_N 64

static const uint8_t TOTEM_MAGIC[2] = {0xA7, 0x74};
static const uint8_t TOTEM_BCAST[6] = {0xFF,0xFF,0xFF,0xFF,0xFF,0xFF};
static const uint8_t TOTEM_ZERO[6]  = {0,0,0,0,0,0};

// types -> totem_types.h
static TotemPeer totem_peers[TOTEM_MAX_PEERS];
int totem_peer_count = 0;
bool totem_running = false;
bool totem_sos = false;
static unsigned long totem_pair_until = 0;
uint8_t totem_my_mac[6];
static QueueHandle_t totem_rx_queue = nullptr;

bool totem_bond_latched = false;
uint8_t totem_bond_mac[6] = {};

TotemStats totem_stats;
static TotemRecent totem_recent[TOTEM_RECENT_N];
size_t totem_recent_cursor = 0;
uint32_t totem_flash_until = 0;
uint16_t totem_flash_color = 0xFFFF;
uint32_t totem_cap_nonce = 0;
uint16_t totem_group_uid = 0;
uint32_t totem_group_until = 0;
uint8_t totem_dg_color = 0;
const uint8_t TOTEM_DG_COLORS[][3] = {
    {0xFF,0x40,0x00}, {0x00,0xFF,0x00}, {0x00,0x00,0xFF},
    {0xFF,0xFF,0xFF}, {0xFF,0x00,0xFF}, {0xFF,0xFF,0x00}
};

// BLE Totem impersonation state (flags cross-task -> volatile)
volatile bool totem_ble_connected = false;
volatile bool totem_ble_static_requested = false;
volatile uint8_t totem_ble_conn_mode = 0;
volatile uint8_t totem_ble_frame_schema = 0;
BLECharacteristic* totem_ble_status_char = nullptr;
BLECharacteristic* totem_ble_data_char = nullptr;
QueueHandle_t totem_ble_rx_queue = nullptr;
QueueHandle_t totem_ble_tx_queue = nullptr;
TaskHandle_t totem_ble_tx_task = nullptr;
volatile uint32_t totem_ble_last_peer_sync = 0;
bool totem_ble_active = false;
static bool totem_ble_initialized = false;

static volatile int8_t totem_last_rssi = -127;

// spoof + IMU heading
bool  spoof_mode = false;
float spoof_lat = 0, spoof_lon = 0;
bool  imu_available = false;
bool  imu_calibrated = false;
float imu_heading = 0;
float imu_gyro_bias = 0;
unsigned long imu_last_us = 0;
bool  gps_head_lock = false;

// ───────────────────────── byte helpers ───────────────────────────────
void totemPutF(uint8_t *b, size_t o, float v)    { memcpy(b+o, &v, 4); }
void totemPutI32(uint8_t *b, size_t o, int32_t v){ memcpy(b+o, &v, 4); }
void totemPutU32(uint8_t *b, size_t o, uint32_t v){ memcpy(b+o, &v, 4); }
void totemPutI16(uint8_t *b, size_t o, int16_t v){ memcpy(b+o, &v, 2); }
void totemPutU16(uint8_t *b, size_t o, uint16_t v){ memcpy(b+o, &v, 2); }
float    totemGetF(const uint8_t *b, size_t o)   { float v;    memcpy(&v, b+o, 4); return v; }
uint32_t totemGetU32(const uint8_t *b, size_t o) { uint32_t v; memcpy(&v, b+o, 4); return v; }
uint16_t totemGetU16(const uint8_t *b, size_t o) { uint16_t v; memcpy(&v, b+o, 2); return v; }

// ───────────────────────── geo math ───────────────────────────────────
float totem_get_distance(float lat1, float lon1, float lat2, float lon2) {
    float dlat = (lat2 - lat1) * DEG2RAD;
    float dlon = (lon2 - lon1) * DEG2RAD;
    float a = sinf(dlat/2)*sinf(dlat/2) +
              cosf(lat1*DEG2RAD)*cosf(lat2*DEG2RAD)*sinf(dlon/2)*sinf(dlon/2);
    return EARTH_R_M * 2.0f * atan2f(sqrtf(a), sqrtf(1.0f-a));
}
float totem_get_azimuth(float lat1, float lon1, float lat2, float lon2) {
    float dlon = (lon2 - lon1) * DEG2RAD;
    float y = sinf(dlon) * cosf(lat2 * DEG2RAD);
    float x = cosf(lat1*DEG2RAD)*sinf(lat2*DEG2RAD) -
              sinf(lat1*DEG2RAD)*cosf(lat2*DEG2RAD)*cosf(dlon);
    return fmodf(atan2f(y,x)*RAD2DEG + 360.0f, 360.0f);
}
const char* totem_dir_str(float bearing) {
    if (bearing < 22.5 || bearing >= 337.5) return "N";
    if (bearing < 67.5) return "NE";
    if (bearing < 112.5) return "E";
    if (bearing < 157.5) return "SE";
    if (bearing < 202.5) return "S";
    if (bearing < 247.5) return "SW";
    if (bearing < 292.5) return "W";
    return "NW";
}

// ───────────────────────── peer / esp-now ─────────────────────────────
bool totem_seen_recent(uint16_t tail) {
    uint32_t now = millis();
    for (auto &entry : totem_recent)
        if (entry.tail == tail && (int32_t)(entry.expires - now) > 0) return true;
    totem_recent[totem_recent_cursor] = {tail, now + 30000};
    totem_recent_cursor = (totem_recent_cursor + 1) % TOTEM_RECENT_N;
    return false;
}
// LRU: en cas de table pleine on evince le plus vieux slot NON-bonded NON-actif.
int totem_find_peer(const uint8_t* mac) {
    for (int i = 0; i < totem_peer_count; i++)
        if (memcmp(totem_peers[i].mac, mac, 6) == 0) return i;
    int idx = -1;
    if (totem_peer_count < TOTEM_MAX_PEERS) idx = totem_peer_count++;
    else {
        unsigned long oldest = (unsigned long)-1;
        for (int i = 0; i < totem_peer_count; i++)
            if (!totem_peers[i].bonded && !totem_peers[i].active && totem_peers[i].last_seen <= oldest) {
                oldest = totem_peers[i].last_seen; idx = i;
            }
        if (idx < 0) return -1;   // table saturee de pairs proteges
    }
    memset(&totem_peers[idx], 0, sizeof(TotemPeer));
    memcpy(totem_peers[idx].mac, mac, 6);
    totem_peers[idx].rssi = -127;
    return idx;
}
void totem_add_espnow_peer(const uint8_t* mac) {
    if (!esp_now_is_peer_exist(mac)) {
        esp_now_peer_info_t p = {};
        memcpy(p.peer_addr, mac, 6);
        p.channel = TOTEM_CHANNEL;
        p.encrypt = false;
        p.ifidx = WIFI_IF_STA;
        esp_now_add_peer(&p);
    }
}
bool totem_send(const uint8_t* mac, const uint8_t* data, size_t len) {
    if (!esp_now_is_peer_exist(mac)) totem_add_espnow_peer(mac);
    return esp_now_send(mac, data, len) == ESP_OK;
}

// sanitize un nom recu vers de l'ASCII imprimable (fonts ASCII-only)
void totem_sanitize_name(char* s, uint8_t n) {
    for (uint8_t k = 0; k < n; k++) if (s[k] < 32 || s[k] > 126) s[k] = '?';
}

// ───────────────────────── envoi en rafale non bloquant ───────────────
// Remplace les delay(120)/delay(200) dans les emetteurs (freeze/WDT, surtout
// que group_join part du chemin RX). 1er envoi immediat, le reste programme.
static TotemBurst totem_bursts[4];
void totem_queue_burst(const uint8_t* d, size_t len, int reps, uint32_t interval) {
    if (len > 64) return;
    totem_send(TOTEM_BCAST, d, len);
    if (reps <= 1) return;
    for (auto& b : totem_bursts) if (!b.busy) {
        b.busy = true; memcpy(b.data, d, len); b.len = len;
        b.reps = reps - 1; b.interval = interval; b.next = millis() + interval; return;
    }
}
void totemServiceBursts() {
    uint32_t now = millis();
    for (auto& b : totem_bursts)
        if (b.busy && (int32_t)(now - b.next) >= 0) {
            totem_send(TOTEM_BCAST, b.data, b.len);
            if (--b.reps <= 0) b.busy = false; else b.next = now + b.interval;
        }
}

// ───────────────────────── beacon builders ────────────────────────────
static_assert(71 + TOTEM_NAME_MAX + 5 <= 100, "beacon buffer too small");
size_t totem_build_beacon(uint8_t* b, uint8_t cmd, uint8_t ack,
                          float lat, float lon, const uint8_t* target) {
    const size_t nameLen = strlen(totem_device_name);
    const size_t len = 71 + nameLen + 5;
    memset(b, 0, len);
    b[0] = 0xA7; b[1] = 0x74; b[2] = 0; b[3] = cmd;
    totemPutF(b, 4, lat); totemPutF(b, 8, lon);
    b[12] = 0xFF; b[13] = 0;
    totemPutI16(b, 14, 0);
    b[16] = totem_sos ? 1 : 0;
    b[17] = 2; b[18] = ack;
    totemPutI16(b, 25, 0);
    totemPutI32(b, 27, -1); totemPutI32(b, 31, -1);
    b[35] = 1; b[36] = 5; b[37] = 1; b[38] = 0;
    totemPutI16(b, 39, -500);
    totemPutU16(b, 41, (uint16_t)(millis() / 60000));
    totemPutF(b, 43, 0.0f);
    totemPutI16(b, 47, 0); totemPutI16(b, 49, 0);
    totemPutF(b, 51, 0.0f); totemPutF(b, 55, 0.0f);
    b[59] = 0; totemPutI32(b, 60, 0); totemPutI32(b, 64, 0);
    b[68] = 0; b[69] = 0; b[70] = (uint8_t)nameLen;
    memcpy(b + 71, totem_device_name, nameLen);
    size_t o = 71 + nameLen;
    b[o] = 0; b[o+1] = 1; totemPutU16(b, o+2, 0); b[o+4] = 100;
    return len;
}
void totem_send_mesh(float lat, float lon) {
    uint8_t b[45]; memset(b, 0, 45);
    b[0] = 0xA7; b[1] = 0x74; b[2] = 2; b[3] = 0;
    memcpy(b + 4, totem_my_mac, 6);
    totemPutF(b, 10, lat); totemPutF(b, 14, lon);
    b[18] = 0xFF; b[19] = totem_sos ? 1 : 0;
    uint16_t tail = (uint16_t)(esp_random() % 65534 + 1);
    totemPutU16(b, 20, tail);
    b[22] = 1; b[23] = (uint8_t)-127; b[24] = 0;
    totemPutI16(b, 25, -1); totemPutI16(b, 27, -1);
    b[29] = 0; b[30] = TOTEM_MESH_HOPS;
    totemPutI32(b, 31, 2000000000);
    totemPutF(b, 35, lat); totemPutF(b, 39, lon);
    totemPutI16(b, 43, -1);
    totem_seen_recent(tail);
    if (totem_send(TOTEM_BCAST, b, 45)) totem_stats.meshTx++;
}
void totem_send_pair_beacon(const uint8_t* mac, bool ack) {
    uint8_t buf[71 + TOTEM_NAME_MAX + 5];
    float lat = gpsFixLive() ? gps.location.lat() : 0;
    float lon = gpsFixLive() ? gps.location.lng() : 0;
    size_t n = totem_build_beacon(buf, 1, ack ? 1 : 0, lat, lon, nullptr);
    totem_send(ack ? mac : TOTEM_BCAST, buf, n);
    totem_stats.pairTx++;
}
void totem_send_position(float lat, float lon) {
    uint8_t buf[71 + TOTEM_NAME_MAX + 5];
    size_t n = totem_build_beacon(buf, 0, 0, lat, lon, nullptr);
    totem_send(TOTEM_BCAST, buf, n);
}

// ───────────────────────── persistence (NVS) ──────────────────────────
void totem_save_bonds() {
    Preferences prefs; prefs.begin("totem", false);
    uint8_t blob[1 + TOTEM_MAX_PEERS * 6] = {}; uint8_t cnt = 0;
    for (int i = 0; i < totem_peer_count && cnt < TOTEM_MAX_PEERS; i++)
        if (totem_peers[i].bonded) { memcpy(blob + 1 + cnt * 6, totem_peers[i].mac, 6); cnt++; }
    blob[0] = cnt;
    prefs.putBytes("bonds", blob, 1 + cnt * 6);
    prefs.end();
}
void totem_load_bonds() {
    Preferences prefs; prefs.begin("totem", true);
    uint8_t blob[1 + TOTEM_MAX_PEERS * 6] = {};
    size_t n = prefs.getBytes("bonds", blob, sizeof(blob));
    prefs.end();
    if (!n) return;
    uint8_t cnt = min((uint8_t)blob[0], (uint8_t)TOTEM_MAX_PEERS);
    for (uint8_t i = 0; i < cnt && 1 + (i+1)*6 <= n; i++) {
        int idx = totem_find_peer(blob + 1 + i * 6);
        if (idx >= 0) { totem_peers[idx].bonded = true; totem_add_espnow_peer(blob + 1 + i * 6); }
    }
}
bool totem_load_name() {
    Preferences prefs; prefs.begin("totem", true);
    String s = prefs.getString("name", "");
    prefs.end();
    if (s.length()) { s.toCharArray(totem_device_name, TOTEM_NAME_MAX + 1); return true; }
    return false;
}
void totem_save_name() {
    Preferences prefs; prefs.begin("totem", false);
    prefs.putString("name", totem_device_name);
    prefs.end();
}

// ───────────────────────── control / caps / find ──────────────────────
void totem_send_control_ack(const uint8_t* dest, uint8_t status, uint8_t orig_cat, uint8_t orig_cmd, uint16_t crc) {
    uint8_t ack[10] = {0xA7, 0x74, TOTEM_EXT_CATEGORY, TOTEM_EXT_ACK, status, orig_cat, orig_cmd};
    totemPutU16(ack, 7, crc); totem_send(dest, ack, 10);
}
void totem_send_cap_report(const uint8_t* dest, uint32_t nonce) {
    uint8_t r[17] = {0xA7, 0x74, TOTEM_EXT_CATEGORY, TOTEM_EXT_CAP_REPORT, 5, 1, 0};
    totemPutU32(r, 7, TOTEM_LOCAL_CAPS); r[11] = 100; r[12] = 0; totemPutU32(r, 13, nonce);
    totem_send(dest, r, 17);
}
void totem_send_cap_query() {
    totem_cap_nonce = esp_random(); if (!totem_cap_nonce) totem_cap_nonce = 1;
    uint8_t q[8] = {0xA7, 0x74, TOTEM_EXT_CATEGORY, TOTEM_EXT_CAP_QUERY};
    totemPutU32(q, 4, totem_cap_nonce); totem_send(TOTEM_BCAST, q, 8);
}
void totem_handle_extension(const TotemRxFrame& f) {
    if (f.len < 4) return;
    if (f.data[3] == TOTEM_EXT_CAP_QUERY && f.len >= 8) {
        totem_send_cap_report(f.mac, totemGetU32(f.data, 4)); return;
    }
    if (f.data[3] == TOTEM_EXT_CAP_REPORT && f.len >= 17) {
        uint32_t nonce = totemGetU32(f.data, 13);
        if (!totem_cap_nonce || nonce != totem_cap_nonce) return;  // durci: pas de report hors d'une query active
        int p = totem_find_peer(f.mac);
        if (p >= 0) totem_peers[p].cat = f.data[4];
    }
}
uint16_t totem_crc16(const uint8_t* data, size_t len) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (uint8_t b = 0; b < 8; b++) crc = (crc & 0x8000) ? (uint16_t)((crc << 1) ^ 0x1021) : (uint16_t)(crc << 1);
    }
    return crc;
}
void totem_handle_find(const TotemRxFrame& f) {
    if (f.len < 29) return;
    if (memcmp(f.data + 4, TOTEM_ZERO, 6) != 0 && memcmp(f.data + 4, totem_my_mac, 6) != 0) return;
    if (f.rssi < (int8_t)f.data[13] || f.rssi > (int8_t)f.data[14]) return;
    uint8_t dur = max((uint8_t)1, f.data[25]);
    if (dur > TOTEM_FLASH_MAX_S) dur = TOTEM_FLASH_MAX_S;   // cap anti-takeover
    totem_flash_until = millis() + dur * 1000UL;
    totem_flash_color = M5.Display.color565(f.data[26], f.data[27], f.data[28]);
    totem_send_control_ack(f.mac, TOTEM_ACK_STARTED, 1, 5, totem_crc16(f.data, f.len));
}
void totem_send_dg_find(uint8_t dur, const uint8_t* target) {
    uint8_t m[29] = {0xA7, 0x74, 1, 5};
    memcpy(m + 4, target ? target : TOTEM_ZERO, 6);   // ciblage (ZERO = tous)
    m[13] = (uint8_t)TOTEM_DG_RSSI_MIN;
    for (int i = 15; i <= 24; i++) m[i] = 0xFF;
    m[25] = max((uint8_t)1, dur); if (m[25] > TOTEM_FLASH_MAX_S) m[25] = TOTEM_FLASH_MAX_S;
    m[26] = TOTEM_DG_COLORS[totem_dg_color][0];
    m[27] = TOTEM_DG_COLORS[totem_dg_color][1];
    m[28] = TOTEM_DG_COLORS[totem_dg_color][2];
    totem_queue_burst(m, 29, 3, 120);
}
void totem_send_group_join(uint16_t uid) {
    uint8_t b[16] = {0xA7, 0x74, 7, 1};
    totemPutU16(b, 4, uid); b[6] = 1;
    float lat = gpsFixLive() ? gps.location.lat() : 0;
    float lon = gpsFixLive() ? gps.location.lng() : 0;
    totemPutF(b, 7, lat); totemPutF(b, 11, lon); b[15] = 0xFF;
    totem_queue_burst(b, 16, 2, 200);
}
void totem_handle_smart_group(const TotemRxFrame& f) {
    if (f.len < 21 || f.data[3] != 0) return;
    int8_t instr = (int8_t)f.data[14]; uint16_t uid = totemGetU16(f.data, 15);
    int cnt = (int8_t)f.data[17]; uint16_t timeout = totemGetU16(f.data, 19);
    if (cnt < 0 || 21 + cnt * 16 > (int)f.len) return;
    bool mine = false;
    for (int i = 0; i < cnt; i++) if (memcmp(f.data + 21 + i * 16, totem_my_mac, 6) == 0) mine = true;
    if (instr == -1) { totem_group_uid = 0; totem_group_until = 0; return; }
    if (instr == 1) {
        if (mine) { totem_group_uid = uid; totem_group_until = millis() + timeout; }
        else if (!totem_group_uid && f.rssi >= TOTEM_SMART_GROUP_RSSI) totem_send_group_join(uid);
        return;
    }
    if (instr == 3 && mine) {
        for (int i = 0; i < cnt; i++) {
            const uint8_t* e = f.data + 21 + i * 16;
            if (memcmp(e, totem_my_mac, 6) == 0) continue;
            int p = totem_find_peer(e); if (p < 0) continue;
            totem_peers[p].lat = totemGetF(e, 6); totem_peers[p].lon = totemGetF(e, 10);
            if (!totem_peers[p].bonded) totem_stats.bonds++;
            totem_peers[p].bonded = true; totem_add_espnow_peer(e);
        }
        totem_group_uid = uid; totem_group_until = millis() + timeout;
        totem_save_bonds();
    }
}

// ───────────────────────── rx callbacks ───────────────────────────────
void totem_promiscuous_rx_cb(void* buf, wifi_promiscuous_pkt_type_t type) {
    if (type != WIFI_PKT_MGMT && type != WIFI_PKT_DATA) return;
    const wifi_promiscuous_pkt_t* pkt = (const wifi_promiscuous_pkt_t*)buf;
    totem_last_rssi = pkt->rx_ctrl.rssi;
}
void totem_espnow_recv_cb(const uint8_t* mac, const uint8_t* data, int len) {
    if (!totem_rx_queue || !mac || !data || len <= 0 || len > 250) return;
    TotemRxFrame frame = {};
    memcpy(frame.mac, mac, 6);
    frame.rssi = totem_last_rssi;
    frame.receivedAt = millis();
    frame.len = (uint16_t)len;
    memcpy(frame.data, data, len);
    xQueueSend(totem_rx_queue, &frame, 0);
}

// ───────────────────────── bonding ────────────────────────────────────
void totem_complete_bond(const uint8_t* mac) {
    totem_add_espnow_peer(mac);
    int idx = totem_find_peer(mac);
    if (idx >= 0) totem_peers[idx].bonded = true;
    totem_stats.bonds++;
    totem_bond_latched = false; totem_pair_until = 0;
    totem_save_bonds();
}
void totem_handle_pair(int p, uint8_t ack, int8_t rssi) {
    if (millis() < totem_group_until) return;
    if (p < 0 || totem_peers[p].bonded) return;
    totem_stats.pairRx++;
    if (rssi < TOTEM_BONDING_RSSI && rssi != -127) return;
    unsigned long now = millis();
    if (now >= totem_pair_until) return;   // pairing non arme -> on ne latche pas
    if (!totem_bond_latched) {
        memcpy(totem_bond_mac, totem_peers[p].mac, 6);
        totem_bond_latched = true;
        totem_add_espnow_peer(totem_bond_mac);
    }
    if (totem_bond_latched && memcmp(totem_peers[p].mac, totem_bond_mac, 6) == 0) {
        if (ack) totem_complete_bond(totem_peers[p].mac);
        else     totem_send_pair_beacon(totem_peers[p].mac, true);
    }
}
void totem_handle_rx(const TotemRxFrame& f) {
    if (f.len < 4 || f.data[0] != 0xA7 || f.data[1] != 0x74) return;
    totem_stats.rx++;
    uint8_t cat = f.data[2], cmd = f.data[3];
    int p = totem_find_peer(f.mac);
    if (p < 0) return;
    TotemPeer& peer = totem_peers[p];
    peer.rssi = f.rssi; peer.cat = cat; peer.last_seen = millis(); peer.active = true;

    if (cat == 0 && f.len >= 19) {
        peer.lat = totemGetF(f.data, 4);
        peer.lon = totemGetF(f.data, 8);
        peer.sos = f.data[16];
        if (f.len >= 72 && f.data[70] > 0 && f.data[70] <= 20) {
            uint8_t n = f.data[70];
            if (71 + n <= f.len) { memcpy(peer.name, f.data + 71, n); peer.name[n] = 0; totem_sanitize_name(peer.name, n); }
        }
        if (cmd == 1) totem_handle_pair(p, (f.len > 18) ? f.data[18] : 0, f.rssi);
        if (gpsFixLive() && (peer.lat != 0 || peer.lon != 0)) {
            float myLat = gps.location.lat(), myLon = gps.location.lng();
            peer.distance = totem_get_distance(myLat, myLon, peer.lat, peer.lon);
            peer.bearing  = totem_get_azimuth(myLat, myLon, peer.lat, peer.lon);
        }
    }
    if (cat == 2 && f.len >= 35) {
        const uint8_t* origin = f.data + 4;
        if (memcmp(origin, totem_my_mac, 6) != 0) {
            int oi = totem_find_peer(origin);
            if (oi >= 0) {
                totem_peers[oi].lat = totemGetF(f.data, 10);
                totem_peers[oi].lon = totemGetF(f.data, 14);
                totem_peers[oi].sos = f.data[19];
                totem_peers[oi].hops = f.data[29];
                totem_peers[oi].cat = 2;
                totem_peers[oi].active = true;
                totem_peers[oi].last_seen = millis();
                if (f.data[29] == 0) totem_peers[oi].rssi = f.rssi;
            }
        }
        uint16_t tail = totemGetU16(f.data, 20);
        uint8_t hop = f.data[29], maxHop = f.data[30];
        if (!totem_seen_recent(tail) && hop + 1 < maxHop) {
            uint8_t relay[250]; int rlen = min((int)f.len, 249);
            memcpy(relay, f.data, rlen);
            relay[29] = hop + 1;
            if (f.len >= 43 && gpsFixLive()) {
                totemPutF(relay, 35, gps.location.lat());
                totemPutF(relay, 39, gps.location.lng());
            }
            if (totem_send(TOTEM_BCAST, relay, rlen)) totem_stats.relayed++;
        }
    }
    if (cat == 1 && cmd == 5) totem_handle_find(f);
    if (cat == 7) totem_handle_smart_group(f);
    if (cat == TOTEM_EXT_CATEGORY) totem_handle_extension(f);
}

// ───────────────────────── BLE impersonation ──────────────────────────
void totem_ble_notify_data(const uint8_t* data, size_t len) {
    if (!totem_ble_tx_queue || !data || !len || len > 250) return;
    TotemBleFrame frame{}; frame.len = len; memcpy(frame.data, data, len);
    xQueueSend(totem_ble_tx_queue, &frame, 0);
}
void totem_ble_tx_worker(void*) {
    TotemBleFrame frame{};
    for (;;) {
        if (!totem_ble_tx_queue || xQueueReceive(totem_ble_tx_queue, &frame, portMAX_DELAY) != pdTRUE) continue;
        if (!totem_ble_connected || !totem_ble_data_char || !frame.len) continue;
        totem_ble_data_char->setValue(frame.data, frame.len);
        totem_ble_data_char->notify();   // notify (pas indicate): pas de stall si client lent/absent
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
size_t totem_ble_build_static(uint8_t* b) {
    const char* name = totem_device_name;
    size_t nameLen = min((size_t)strlen(name), (size_t)20);
    const char branch[] = "totem"; size_t branchLen = 5;
    size_t len = 43 + nameLen + branchLen;
    memset(b, 0, len);
    b[0] = 1; b[1] = 2; b[2] = (uint8_t)len;
    memcpy(b + 3, totem_my_mac, 6);
    b[16] = 5; b[17] = 0; b[18] = 1;
    b[40] = (uint8_t)nameLen; b[41] = (uint8_t)branchLen; b[42] = 0;
    memcpy(b + 43, name, nameLen);
    memcpy(b + 43 + nameLen, branch, branchLen);
    return len;
}
size_t totem_ble_build_peer_ping(const TotemPeer& p, uint8_t* b) {
    const char* name = p.name[0] ? p.name : "unknown";
    size_t nameLen = min((size_t)strlen(name), (size_t)20);
    size_t len = 53 + nameLen; memset(b, 0, len);
    b[0] = 6; b[1] = 2; b[2] = (uint8_t)len;
    memcpy(b + 3, p.mac, 6);
    b[9] = p.hops;
    totemPutF(b, 10, p.lat); totemPutF(b, 14, p.lon);
    b[18] = 0xFF; b[19] = 0xFF;
    int16_t neg1 = -1; memcpy(b + 20, &neg1, 2);
    b[22] = p.sos ? 1 : 0; b[24] = 80; b[25] = 0xFF;
    b[28] = (uint8_t)nameLen; b[29] = (uint8_t)p.rssi;
    memcpy(b + 50, name, nameLen);
    b[50 + nameLen] = 0xFF;
    return len;
}
size_t totem_ble_build_peer_sync(uint8_t* b, size_t maxLen) {
    memset(b, 0, maxLen);
    b[0] = 6; b[1] = 7; size_t offset = 4; uint8_t count = 0;
    for (int i = 0; i < totem_peer_count; i++) {
        if (!totem_peers[i].bonded || offset + 6 > maxLen) continue;
        memcpy(b + offset, totem_peers[i].mac, 6); offset += 6; count++;
    }
    b[2] = (uint8_t)offset; b[3] = count;
    return offset;
}
void totem_ble_send_peer_list() {
    uint32_t now = millis();
    if (totem_ble_last_peer_sync && (int32_t)(now - totem_ble_last_peer_sync) < 2000) return;
    totem_ble_last_peer_sync = now;
    // chunk <= MTU-3 : la sync agregee peut depasser une notif, on borne a 180o utiles
    uint8_t b[183];
    size_t syncLen = totem_ble_build_peer_sync(b, sizeof(b));
    totem_ble_notify_data(b, syncLen);
    for (int i = 0; i < totem_peer_count; i++) {
        if (!totem_peers[i].bonded) continue;
        totem_ble_notify_data(b, totem_ble_build_peer_ping(totem_peers[i], b));
    }
}
void totem_ble_handle_bond(const TotemBleFrame& frame) {
    if (frame.len < 53) return;
    const uint8_t* mac = frame.data + 3;
    if (memcmp(mac, TOTEM_ZERO, 6) == 0 || memcmp(mac, TOTEM_BCAST, 6) == 0) return;
    int p = totem_find_peer(mac);
    if (p < 0) return;
    totem_peers[p].active = true;
    totem_peers[p].lat = totemGetF(frame.data, 9);
    totem_peers[p].lon = totemGetF(frame.data, 13);
    totem_peers[p].sos = frame.data[32] & 1;
    uint8_t nameLen = min((uint8_t)(frame.data[52]), (uint8_t)20);
    if ((size_t)(53 + nameLen) <= frame.len) {
        memcpy(totem_peers[p].name, frame.data + 53, nameLen);
        totem_peers[p].name[nameLen] = 0;
        totem_sanitize_name(totem_peers[p].name, nameLen);
    }
    totem_add_espnow_peer(mac);
    if (!totem_peers[p].bonded) totem_stats.bonds++;
    totem_peers[p].bonded = true;
    totem_save_bonds();
}
void totem_ble_handle_frame(const TotemBleFrame& frame) {
    if (frame.len < 2) return;
    uint8_t cat = frame.data[0], cmd = frame.data[1];
    if (cat == 0 && cmd == 1) {
        totem_ble_conn_mode = frame.len >= 3 ? frame.data[2] : 0;
        totem_ble_frame_schema = frame.len >= 4 ? frame.data[3] : 0;
    } else if (cat == 1) {
        totem_ble_static_requested = true;
    } else if (cat == 12 && cmd == 3) {
        uint8_t status = 3;
        if (totem_ble_status_char) { totem_ble_status_char->setValue(&status, 1); totem_ble_status_char->notify(); }
    } else if (cat == 6 && (cmd == 0 || cmd == 1 || cmd == 8)) {
        totem_ble_send_peer_list();
    } else if (cat == 6 && cmd == 6) {
        totem_ble_handle_bond(frame);
    } else if (cat == 6 && cmd == 3 && frame.len >= 12 && (frame.data[11] & 1)) {
        const uint8_t* m = frame.data + 2;    // unbond: lookup non-allouant (anti table-fill + wear NVS)
        for (int i = 0; i < totem_peer_count; i++)
            if (memcmp(totem_peers[i].mac, m, 6) == 0) {
                totem_peers[i].bonded = false; esp_now_del_peer(totem_peers[i].mac); totem_save_bonds(); break;
            }
    }
}
class TotemBleServerCb : public BLEServerCallbacks {
    void onConnect(BLEServer*) override {
        totem_ble_connected = true; totem_ble_conn_mode = 0;
        totem_ble_frame_schema = 0; totem_ble_last_peer_sync = 0;
        if (totem_ble_status_char) { uint8_t s = 3; totem_ble_status_char->setValue(&s, 1); totem_ble_status_char->notify(); }
    }
    void onDisconnect(BLEServer* server) override {
        totem_ble_connected = false; totem_ble_conn_mode = 0;
        totem_ble_frame_schema = 0; totem_ble_last_peer_sync = 0;
        if (totem_ble_tx_queue) xQueueReset(totem_ble_tx_queue);
        server->startAdvertising();
    }
};
class TotemBleDataCb : public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic* characteristic) override {
        size_t len = characteristic->getLength();
        if (!totem_ble_rx_queue || !len || len > 250) return;
        TotemBleFrame frame{}; frame.len = len;
        memcpy(frame.data, characteristic->getData(), len);
        xQueueSend(totem_ble_rx_queue, &frame, 0);
    }
};
TotemBleServerCb totem_ble_server_cb;
TotemBleDataCb   totem_ble_data_cb;
static BLEServer*  totem_ble_server  = nullptr;
static BLEService* totem_ble_service = nullptr;

bool totem_start_ble() {
    if (!totem_ble_initialized) { BLEDevice::init("totem"); totem_ble_initialized = true; }
    else esp_ble_gap_set_device_name("totem");
    BLEDevice::setMTU(200);
    if (!totem_ble_server) {
        totem_ble_server = BLEDevice::createServer();
        if (!totem_ble_server) return false;
        totem_ble_server->setCallbacks(&totem_ble_server_cb);
    }
    if (!totem_ble_service) {
        totem_ble_service = totem_ble_server->createService("7913b588-0000-4635-b066-baa2cfc197cf");
        totem_ble_status_char = totem_ble_service->createCharacteristic(
            "7913b588-0001-4635-b066-baa2cfc197cf",
            BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE |
            BLECharacteristic::PROPERTY_WRITE_NR | BLECharacteristic::PROPERTY_NOTIFY |
            BLECharacteristic::PROPERTY_INDICATE);
        totem_ble_data_char = totem_ble_service->createCharacteristic(
            "7913b588-0002-4635-b066-baa2cfc197cf",
            BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_WRITE |
            BLECharacteristic::PROPERTY_WRITE_NR | BLECharacteristic::PROPERTY_NOTIFY |
            BLECharacteristic::PROPERTY_INDICATE);
        totem_ble_status_char->addDescriptor(new BLE2902());
        totem_ble_data_char->addDescriptor(new BLE2902());
        totem_ble_status_char->setCallbacks(&totem_ble_data_cb);
        totem_ble_data_char->setCallbacks(&totem_ble_data_cb);
        totem_ble_service->start();
        // config advertising UNE SEULE FOIS (addServiceUUID push_back sans dedup -> adv >31o apres toggle)
        BLEAdvertising* adv = BLEDevice::getAdvertising();
        adv->addServiceUUID("7913b588-0000-4635-b066-baa2cfc197cf");
        adv->setAppearance(1361);
        adv->setScanResponse(true);
        adv->setMinPreferred(0x06);
    } else totem_ble_service->start();
    if (!totem_ble_rx_queue) totem_ble_rx_queue = xQueueCreate(8, sizeof(TotemBleFrame));
    if (!totem_ble_tx_queue) totem_ble_tx_queue = xQueueCreate(16, sizeof(TotemBleFrame));
    if (totem_ble_tx_queue && !totem_ble_tx_task)
        xTaskCreatePinnedToCore(totem_ble_tx_worker, "ble-totem-tx", 4096, nullptr, 1, &totem_ble_tx_task, 0);
    BLEDevice::startAdvertising();
    totem_ble_active = true;
    return true;
}
void totem_service_ble() {
    TotemBleFrame frame;
    while (totem_ble_rx_queue && xQueueReceive(totem_ble_rx_queue, &frame, 0) == pdTRUE)
        totem_ble_handle_frame(frame);
    if (!totem_ble_static_requested || !totem_ble_data_char) return;
    totem_ble_static_requested = false;
    uint8_t data[80]; size_t len = totem_ble_build_static(data);
    totem_ble_notify_data(data, len);
}
// Ne detruit NI task NI queues (course cross-core / UAF). Le worker jete les
// frames hors-connexion, donc le laisser vivre au repos est sans danger.
void totem_stop_ble() {
    if (!totem_ble_active) return;
    totem_ble_active = false; totem_ble_connected = false;
    if (totem_ble_tx_queue) xQueueReset(totem_ble_tx_queue);
    if (totem_ble_rx_queue) xQueueReset(totem_ble_rx_queue);
    BLEDevice::getAdvertising()->stop();
    if (totem_ble_service) totem_ble_service->stop();
}

// ───────────────────────── radio lifecycle ────────────────────────────
void totemRadioStartESPNOW(bool lr) {
    esp_wifi_set_channel(TOTEM_CHANNEL, WIFI_SECOND_CHAN_NONE);
    if (lr) {
        esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_LR);
        esp_wifi_config_espnow_rate(WIFI_IF_STA, WIFI_PHY_RATE_LORA_250K);
    } else {
        esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B|WIFI_PROTOCOL_11G|WIFI_PROTOCOL_11N);
        esp_wifi_config_espnow_rate(WIFI_IF_STA, WIFI_PHY_RATE_24M);  // rate valide en 11b/g/n
    }
    if (esp_now_init() != ESP_OK) { Serial.println("[radio] re-init FAILED"); return; }
    esp_now_register_recv_cb(totem_espnow_recv_cb);
    esp_wifi_set_promiscuous(true);                          // re-arme le RSSI apres toggle
    esp_wifi_set_promiscuous_rx_cb(totem_promiscuous_rx_cb);
    totem_add_espnow_peer(TOTEM_BCAST);
}
bool totemRadioStart() {
    WiFi.mode(WIFI_OFF); delay(80);
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    esp_wifi_set_channel(TOTEM_CHANNEL, WIFI_SECOND_CHAN_NONE);
    esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_LR);
    esp_wifi_config_espnow_rate(WIFI_IF_STA, WIFI_PHY_RATE_LORA_250K);
    if (esp_now_init() != ESP_OK) return false;
    if (!totem_rx_queue) totem_rx_queue = xQueueCreate(24, sizeof(TotemRxFrame));
    esp_wifi_set_promiscuous(true);
    esp_wifi_set_promiscuous_rx_cb(totem_promiscuous_rx_cb);
    totem_peer_count = 0; totem_running = true; totem_sos = false;
    totem_pair_until = 0; totem_bond_latched = false;
    memset(&totem_stats, 0, sizeof(totem_stats));
    totem_recent_cursor = 0; memset(totem_recent, 0, sizeof(totem_recent));
    memset(totem_peers, 0, sizeof(totem_peers));
    totem_flash_until = 0; totem_group_uid = 0; totem_group_until = 0;
    esp_now_register_recv_cb(totem_espnow_recv_cb);
    totem_add_espnow_peer(TOTEM_BCAST);
    if (esp_wifi_get_mac(WIFI_IF_STA, totem_my_mac) != ESP_OK ||
        memcmp(totem_my_mac, TOTEM_ZERO, 6) == 0)
        esp_read_mac(totem_my_mac, ESP_MAC_WIFI_STA);
    totem_load_bonds();
    return true;
}
// Bascule BLE : LR->regulier pour coexistence propre (le controleur BT reste
// initialise une fois pour toutes). Sur echec BLE on restaure le LR.
void totemBleToggle() {
    if (!totem_ble_active) {
        esp_now_unregister_recv_cb(); esp_now_deinit();
        totemRadioStartESPNOW(false);
        if (!totem_start_ble()) { esp_now_unregister_recv_cb(); esp_now_deinit(); totemRadioStartESPNOW(true); }
    } else {
        totem_stop_ble();
        esp_now_unregister_recv_cb(); esp_now_deinit();
        totemRadioStartESPNOW(true);
    }
}

// ───────────────────────── service (rx/tx/imu) ────────────────────────
static uint32_t totem_last_tx = 0, totem_last_mesh = 0;

void totemServiceRx() {
    if (!totem_rx_queue) return;
    TotemRxFrame f;
    int guard = 24;
    while (guard-- > 0 && xQueueReceive(totem_rx_queue, &f, 0) == pdTRUE)
        totem_handle_rx(f);
}
void totemServiceTx() {
    unsigned long now = millis();
    bool pairing = (now < totem_pair_until);
    unsigned long tx_interval = pairing ? (50 + (esp_random() % 51)) : TOTEM_TX_INTERVAL;
    if (now - totem_last_tx >= tx_interval) {
        totem_last_tx = now;
        if (pairing) {
            if (totem_bond_latched) totem_send_pair_beacon(totem_bond_mac, true);
            else totem_send_pair_beacon(TOTEM_BCAST, false);
        } else if (spoof_mode) {
            totem_send_position(spoof_lat, spoof_lon);
        } else {
            float lat = gpsFixLive() ? gps.location.lat() : 0;
            float lon = gpsFixLive() ? gps.location.lng() : 0;
            totem_send_position(lat, lon);
        }
    }
    if (TOTEM_MESH_TX_MS > 0 && now - totem_last_mesh >= TOTEM_MESH_TX_MS) {
        totem_last_mesh = now;
        float lat = spoof_mode ? spoof_lat : (gpsFixLive() ? gps.location.lat() : 0);
        float lon = spoof_mode ? spoof_lon : (gpsFixLive() ? gps.location.lng() : 0);
        totem_send_mesh(lat, lon);
    }
    if (totem_bond_latched && now >= totem_pair_until) totem_bond_latched = false;
    if (totem_group_until && now >= totem_group_until) { totem_group_uid = 0; totem_group_until = 0; }
    for (int i = 0; i < totem_peer_count; i++)
        if (totem_peers[i].active && (int32_t)(now - totem_peers[i].last_seen) > (int32_t)TOTEM_PEER_TIMEOUT)
            totem_peers[i].active = false;

    // recalcul live distance/bearing pour TOUS les pairs (mesh inclus) + a chaque mouvement
    if (gpsFixLive()) {
        float ml = gps.location.lat(), mo = gps.location.lng();
        for (int i = 0; i < totem_peer_count; i++)
            if (totem_peers[i].active && (totem_peers[i].lat != 0 || totem_peers[i].lon != 0)) {
                totem_peers[i].distance = totem_get_distance(ml, mo, totem_peers[i].lat, totem_peers[i].lon);
                totem_peers[i].bearing  = totem_get_azimuth(ml, mo, totem_peers[i].lat, totem_peers[i].lon);
            }
    }

    // IMU: adapte le biais des qu'immobile (meme non calibre), integre si calibre
    if (imu_available) {
        unsigned long now_us = micros();
        float dt = (now_us - imu_last_us) / 1000000.0f;
        imu_last_us = now_us;
        if (dt > 0 && dt < 0.5f) {
            float ax, ay, az, gx, gy, gz;
            if (M5.Imu.getGyro(&gx, &gy, &gz) && M5.Imu.getAccel(&ax, &ay, &az)) {
                float an = sqrtf(ax*ax + ay*ay + az*az);
                if (an > 0.1f) {
                    ax/=an; ay/=an; az/=an;
                    float yawRate = gx*ax + gy*ay + gz*az;
                    float gmag = sqrtf(gx*gx + gy*gy + gz*gz);
                    float rate = yawRate - imu_gyro_bias;
                    if (gmag < 0.8f) imu_gyro_bias += 0.02f * (yawRate - imu_gyro_bias);
                    else if (imu_calibrated && fabsf(rate) > 0.6f) {
                        imu_heading -= rate * dt;           // NOTE: signe a valider sur HW (BMI270 montage)
                        imu_heading = fmodf(imu_heading + 360.0f, 360.0f);
                    }
                }
            }
        }
    } else imu_last_us = micros();
}

// device heading: GPS course (fraiche) prioritaire, sinon IMU, sinon N-up
float deviceHeading(int* headSrc) {
    float devHeading = 0; int src = 0;
    float spd = gps.speed.isValid() ? gps.speed.kmph() : 0.0f;
    bool courseLive = gps.course.isValid() && gps.speed.isValid() &&
                      gps.course.age() < GPS_STALE_MS && gps.speed.age() < GPS_STALE_MS;
    if (courseLive && (spd > 3.0 || (gps_head_lock && spd > 1.0))) {
        gps_head_lock = true;
        devHeading = gps.course.deg(); src = 1;
        if (imu_available) { imu_heading = devHeading; imu_calibrated = true; }
    } else {
        gps_head_lock = false;
        if (imu_available && imu_calibrated) { devHeading = imu_heading; src = 2; }
    }
    if (headSrc) *headSrc = src;
    return devHeading;
}

// calibration "zero cap" (IMU): non bloquante pour les sous-systemes, rejette le mouvement
void imuCalibrateNorth() {
    if (!imu_available) return;
    hudBootMsg("HOLD STILL");
    float sum = 0; int ns = 0; uint32_t t0 = millis();
    while (millis() - t0 < 900) {
        M5.update(); feedGPS(); totemServiceRx();
        if (millis() - t0 > 150) {              // ignore le debut (relache du bouton)
            float ax, ay, az, gx, gy, gz;
            if (M5.Imu.getAccel(&ax, &ay, &az) && M5.Imu.getGyro(&gx, &gy, &gz)) {
                float an = sqrtf(ax*ax + ay*ay + az*az), gmag = sqrtf(gx*gx + gy*gy + gz*gz);
                if (an > 0.1f && gmag < 1.5f && fabsf(an - 1.0f) < 0.08f) {
                    ax/=an; ay/=an; az/=an; sum += gx*ax + gy*ay + gz*az; ns++;
                }
            }
        }
        delay(5);
    }
    if (ns >= 30) imu_gyro_bias = sum / ns;     // sinon on garde l'ancien biais
    imu_heading = 0; imu_calibrated = true; imu_last_us = micros();
}

// ============================================================================
//  App / UI glue  (ecrans dans hud.ino)
// ============================================================================
// enum Screen -> totem_types.h
Screen  g_screen = SCR_SPLASH;
Screen  g_compassBack = SCR_INFO;   // d'ou on est entre dans le compas
int     g_menuSel = 0, g_listSel = 0, g_infoPeer = -1;
uint32_t g_splashUntil = 0, g_lastInput = 0;

// input edges
bool g_actNext=false, g_actPrev=false, g_actSelect=false, g_actBack=false, g_actAux=false, g_actEnterSwipe=false;
int  g_tapX=-1, g_tapY=-1;

// ordre des peers tries par RSSI (hysteresis anti-reshuffle)
int g_order[TOTEM_MAX_PEERS]; int g_orderCount = 0;
void rebuildOrder() {
    g_orderCount = 0;
    for (int i = 0; i < totem_peer_count; i++) if (totem_peers[i].active) g_order[g_orderCount++] = i;
    for (int a = 0; a < g_orderCount; a++)
        for (int b = a+1; b < g_orderCount; b++)
            if (totem_peers[g_order[b]].rssi > totem_peers[g_order[a]].rssi + 4) {   // +4 = hysteresis
                int t = g_order[a]; g_order[a] = g_order[b]; g_order[b] = t;
            }
}

// ───────────────────────── input (buttons + touch) ────────────────────
static int touchStartX=-1, touchStartY=-1; static bool touchDown=false; static uint32_t touchStartMs=0;
void pollInput() {
    g_actNext=g_actPrev=g_actSelect=g_actBack=g_actAux=g_actEnterSwipe=false;
    g_tapX=g_tapY=-1;
    bool any=false;

    if (M5.BtnA.wasClicked()) { g_actNext = true; any=true; }
    if (M5.BtnA.wasHold())    { g_actAux  = true; any=true; }
    if (M5.BtnB.wasClicked()) { g_actSelect = true; any=true; }
    if (M5.BtnB.wasHold())    { g_actBack = true; any=true; }
    if (M5.BtnPWR.wasClicked()){ g_actBack = true; any=true; }

    auto t = M5.Touch.getDetail();
    if (t.isPressed()) {
        if (!touchDown) { touchDown = true; touchStartX = t.x; touchStartY = t.y; touchStartMs = millis(); }
    } else if (touchDown) {
        touchDown = false; any=true;
        int dx = t.x - touchStartX, dy = t.y - touchStartY;
        int adx = abs(dx), ady = abs(dy);
        uint32_t dur = millis() - touchStartMs;
        if (adx < 45 && ady < 45) { g_tapX = touchStartX; g_tapY = touchStartY; }   // tap
        else if (dur < 400) {                                                        // flick rapide
            if (ady > adx * 3 / 2)      { if (dy < 0) g_actNext = true; else g_actPrev = true; }
            else if (adx > ady * 3 / 2) { if (dx > 0) g_actBack = true; else g_actEnterSwipe = true; }
        }   // drag lent / diagonal -> ignore
    }
    if (any) g_lastInput = millis();
}

// ───────────────────────── GPS feed + autodetect ──────────────────────
void feedGPS() {
    while (GPSSerial.available() > 0) { int c = GPSSerial.read(); gps_rx_bytes++; gps.encode((char)c); }
}
// teste G10/G11 x 115200/9600, verrouille la 1ere combo qui sort une vraie
// sequence NMEA ($G.. / $P..). hudBootMsg donne un retour pendant la sonde.
void gpsAutoDetect() {
    const int      rxs[]  = {GPS_RX_PIN, GPS_TX_PIN, GPS_RX_PIN, GPS_TX_PIN};
    const uint32_t bds[]  = {115200, 115200, 9600, 9600};
    int bestRx = GPS_RX_PIN; uint32_t bestBaud = GPS_BAUD; int bestScore = -1;
    for (int i = 0; i < 4; i++) {
        GPSSerial.end(); delay(20);
        GPSSerial.begin(bds[i], SERIAL_8N1, rxs[i], -1);
        uint32_t t0 = millis(); int bytes = 0; bool nmea = false; char prev = 0;
        while (millis() - t0 < 1200 && !nmea) {
            while (GPSSerial.available()) {
                char c = GPSSerial.read(); bytes++;
                if (prev == '$' && (c == 'G' || c == 'P')) nmea = true;
                prev = c;
            }
            delay(2);
        }
        int score = bytes + (nmea ? 1000 : 0);
        Serial.printf("[GPS] rx=%d baud=%lu bytes=%d nmea=%d\n", rxs[i], (unsigned long)bds[i], bytes, nmea);
        if (score > bestScore) { bestScore = score; bestRx = rxs[i]; bestBaud = bds[i]; }
        if (nmea) break;
    }
    gps_rx_pin = bestRx; gps_baud = bestBaud; gps_rx_bytes = 0;
    GPSSerial.end(); delay(20);
    GPSSerial.begin(gps_baud, SERIAL_8N1, gps_rx_pin, -1);
    Serial.printf("[GPS] locked rx=%d baud=%lu\n", gps_rx_pin, (unsigned long)gps_baud);
}

// ───────────────────────── setup / loop ───────────────────────────────
void setup() {
    auto cfg = M5.config();
    cfg.internal_imu = true;
    cfg.internal_rtc = true;
    cfg.clear_display = true;
    M5.begin(cfg);
    M5.Display.setRotation(0);
    M5.Display.setBrightness(180);

    Serial.begin(115200);
    imu_available = M5.Imu.isEnabled();
    imu_last_us = micros();

    hudInit();                 // sprite PSRAM d'abord (pour hudBootMsg)
    hudBootMsg("GPS INIT");
    gpsAutoDetect();

    bool haveName = totem_load_name();
    totemRadioStart();         // peuple totem_my_mac
    if (!haveName) {           // nom unique par defaut (sinon tous "TotemWatch")
        snprintf(totem_device_name, sizeof(totem_device_name), "Totem-%02X%02X", totem_my_mac[4], totem_my_mac[5]);
        totem_save_name();
    }

    g_lastInput = millis();
    g_screen = SCR_SPLASH;
    g_splashUntil = millis() + 2200;
}

void loop() {
    M5.update();
    feedGPS();
    pollInput();
    totemServiceRx();
    totemServiceTx();
    totemServiceBursts();
    if (totem_ble_active) totem_service_ble();
    appUpdate();
    hudRender();

    // veille ecran (economie batterie 450mAh) - radio reste up
    static bool dimmed = false;
    if (millis() - g_lastInput > 30000) { if (!dimmed) { M5.Display.setBrightness(0); dimmed = true; } }
    else if (dimmed) { M5.Display.setBrightness(180); dimmed = false; }
}

// ============================================================================
//  CHANGELOG rev.2 (post-audit 33 agents / 109 findings)
//  HIGH : adv BLE config one-shot ; stop_ble sans delete (anti-UAF) ;
//         envoi en rafale non bloquant (anti-freeze/WDT) ; gpsFixLive() age-gate
//         partout ; deviceHeading age-gate (handover IMU).
//  MED  : cap find-flash 30s + annulation ; distance mesh live ; LRU peers ;
//         demigod cible ; unbond BLE non-allouant ; rate 24M en regulier ;
//         autodetect NMEA signature + boot msg ; nom unique NVS ; calib non
//         bloquante ; ZUPT 0.8 ; input flick+deadzone + g_actEnterSwipe ;
//         veille ecran ; (geometrie/hints/hitbox: voir hud.ino).
//  LOW  : sanitize noms ; bonds NVS 32 ; cap nonce ; static_assert beacon ;
//         constantes nommees ; flags BLE volatile ; nettoyage.
//  A valider HW : signe yaw IMU, jauge batterie, MTU sync BLE.
// ============================================================================
