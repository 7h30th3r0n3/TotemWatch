// ============================================================================
//  hud.ino  -  UI glass-cockpit HUD pour TotemWatch (AMOLED rond 466x466)
//  Rendu plein ecran sur sprite 16bpp (fallback 8bpp) en PSRAM. Theme avio.
//  Fonctions sans parametres de struct (indices/globals) -> robuste multi-.ino.
//  Rev.2 : geometrie disque, Font7 digits-only, backplates, hitbox=rect dessine,
//          hints exacts, batterie, boot msg, nav coherente.
// ============================================================================

static M5Canvas  g_spr(&M5.Display);
static LovyanGFX* cv = nullptr;
static bool      g_useSprite = false;

static const int CX = 233, CY = 233, SCRW = 466, SCRH = 466;
static const int R_DISC = 233;

static uint16_t C_BG, C_BG2, C_CYAN, C_CYANDIM, C_AMBER, C_RED, C_GREEN,
                C_GRID, C_TEXT, C_TEXTDIM, C_WHITE;

static inline uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) { return M5.Display.color565(r,g,b); }

// ───────────────────────── helpers texte ──────────────────────────────
void txt(const lgfx::IFont* f, uint16_t color, int x, int y, textdatum_t datum, const char* s) {
    cv->setFont(f); cv->setTextSize(1); cv->setTextColor(color); cv->setTextDatum(datum);
    cv->drawString(s, x, y);
}
void txtf(const lgfx::IFont* f, uint16_t color, int x, int y, textdatum_t datum, const char* fmt, ...) {
    char buf[96]; va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    txt(f, color, x, y, datum, buf);
}
// nom tronque a une largeur px (dans un buffer static) pour ne pas deborder
const char* clampName(const char* s, int maxpx, const lgfx::IFont* f) {
    static char out[32];
    cv->setFont(f); cv->setTextSize(1);
    strncpy(out, s && s[0] ? s : "?", sizeof(out) - 1); out[sizeof(out) - 1] = 0;
    if (cv->textWidth(out) <= maxpx) return out;
    int n = strlen(out);
    while (n > 1 && cv->textWidth(out) > maxpx) { out[--n] = 0; }
    if (n > 1) { out[n - 1] = '.'; }
    return out;
}

// ───────────────────────── primitives HUD ─────────────────────────────
void hudFrame(const char* title, uint16_t accent) {
    cv->fillScreen(C_BG);
    cv->drawCircle(CX, CY, 231, C_BG2);
    cv->drawCircle(CX, CY, 226, rgb(10,20,26));
    cv->drawCircle(CX, CY, 222, C_GRID);
    cv->drawArc(CX, CY, 214, 216, 0, 360, rgb(10,24,30));
    for (int q = 0; q < 4; q++) {
        float a = (q * 90 + 45) * DEG2RAD;
        cv->fillSmoothCircle(CX + (int)(cosf(a)*210), CY + (int)(sinf(a)*210), 3, accent);
    }
    if (title && title[0]) {
        cv->fillArc(CX, CY, 198, 221, 243, 297, rgb(8,16,22));
        cv->drawArc(CX, CY, 197, 198, 240, 300, accent);
        txt(&fonts::FreeSansBold9pt7b, accent, CX, 24, middle_center, title);
    }
}

// barre de statut (arc bas) : gps/peers/ble + batterie (hors compas)
void hudStatusBar() {
    char l[56];
    int sats = gps.satellites.isValid() ? (int)gps.satellites.value() : 0;
    bool fix = gpsFixLive();
    const char* bleTag = totem_ble_active ? (totem_ble_connected ? " B:conn" : " B:adv") : "";
    if (fix) snprintf(l, sizeof(l), "FIX %ds  P%d%s", sats, g_orderCount, bleTag);
    else     snprintf(l, sizeof(l), "NOFIX  P%d%s", g_orderCount, bleTag);
    cv->fillArc(CX, CY, 198, 221, 63, 117, rgb(8,16,22));
    txt(&fonts::Font2, fix ? C_GREEN : C_AMBER, CX, SCRH - 22, middle_center, l);
    // batterie (haut), masquee sur compas ou la boite HDG occupe le haut
    if (g_screen != SCR_COMPASS) {
        int bat = M5.Power.getBatteryLevel();
        if (bat >= 0) txtf(&fonts::Font2, bat < 15 ? C_RED : C_TEXTDIM, CX, 42, middle_center, "%d%%", bat);
    }
}

void drawRssiBars(int x, int y, int rssi, uint16_t col) {
    int bars = 0;
    if (rssi > -55) bars = 5; else if (rssi > -65) bars = 4;
    else if (rssi > -75) bars = 3; else if (rssi > -85) bars = 2;
    else if (rssi > -95) bars = 1;
    for (int i = 0; i < 5; i++) {
        int h = 4 + i * 2;
        cv->fillRect(x + i * 6, y + (12 - h), 4, h, (i < bars) ? col : C_GRID);
    }
}

void hudBootMsg(const char* s) {
    if (!cv) return;
    hudFrame("", C_CYAN);
    txt(&fonts::FreeSansBold9pt7b, C_CYAN, CX, CY, middle_center, s);
    if (g_useSprite) g_spr.pushSprite(0, 0);
}

// ───────────────────────── ecran : SPLASH ─────────────────────────────
void drawSplash() {
    uint32_t now = millis();
    float t = (now % 1500) / 1500.0f;
    hudFrame("", C_CYAN);
    for (int k = 0; k < 3; k++) {
        float p = fmodf(t + k / 3.0f, 1.0f);
        int r = (int)(40 + p * 170);
        cv->drawCircle(CX, CY, r, rgb(0, (uint8_t)(180*(1-p)), (uint8_t)(200*(1-p))));
    }
    cv->fillSmoothCircle(CX, CY, 34, rgb(8,20,26));
    cv->drawCircle(CX, CY, 34, C_CYAN);
    txt(&fonts::FreeSansBold12pt7b, C_CYAN, CX, CY - 6, middle_center, "TOTEM");
    txt(&fonts::Font2, C_TEXTDIM, CX, CY + 14, middle_center, "WATCH");
    txt(&fonts::Font2, C_TEXTDIM, CX, SCRH - 60, middle_center, "ESP-NOW LR  CH6  MESH");
}

// ───────────────────────── ecran : MENU ───────────────────────────────
const char* MENU_ITEMS[] = {"SCANNER","COMPASS","SPOOF GPS","DEMIGOD",
                            "PAIR MGR","CAPABILITIES","BLE APP","SOS BEACON"};
const int   MENU_N = sizeof(MENU_ITEMS) / sizeof(MENU_ITEMS[0]);
int g_menuRowY[16];

void drawMenu() {
    uint32_t now = millis();
    hudFrame("TOTEM // WATCH", C_CYAN);
    float sweep = (now % 4000) / 4000.0f * TWO_PI;
    for (int i = 0; i < 24; i++) {
        float a = sweep - i * 0.045f;
        cv->drawLine(CX, CY, CX + cosf(a)*210, CY + sinf(a)*210, rgb(0, (uint8_t)(70 - i*2), (uint8_t)(80 - i*2)));
    }
    int top = 70, lh = 40;
    for (int i = 0; i < MENU_N; i++) {
        int y = top + i * lh;
        g_menuRowY[i] = y + lh / 2;
        bool sel = (i == g_menuSel);
        bool on  = (i == 2 && spoof_mode) || (i == 7 && totem_sos) || (i == 6 && totem_ble_active);
        if (sel) {
            cv->fillSmoothRoundRect(64, y + 3, 338, lh - 6, 8, rgb(10,30,40));
            cv->drawRoundRect(64, y + 3, 338, lh - 6, 8, C_CYAN);
            cv->fillSmoothRoundRect(70, y + 9, 6, lh - 18, 3, C_CYAN);
        }
        uint16_t col = on ? C_AMBER : (sel ? C_WHITE : C_TEXTDIM);
        txt(&fonts::FreeSansBold9pt7b, col, 90, g_menuRowY[i], middle_left, MENU_ITEMS[i]);
        if (on) txt(&fonts::Font2, C_AMBER, 392, g_menuRowY[i], middle_right, "ON");
    }
    hudStatusBar();
}

// ───────────────────────── ecran : SCANNER ────────────────────────────
void drawScanner() {
    hudFrame("SCANNER", C_CYAN);
    if (g_orderCount == 0) {
        txt(&fonts::FreeSansBold9pt7b, C_AMBER, CX, CY - 10, middle_center, "SCANNING...");
        txt(&fonts::Font2, C_TEXTDIM, CX, CY + 14, middle_center, "no totem peers in range");
        txt(&fonts::Font2, C_TEXTDIM, CX, SCRH - 44, middle_center, "PWR:back");
        hudStatusBar(); return;
    }
    if (g_listSel >= g_orderCount) g_listSel = g_orderCount - 1;
    if (g_listSel < 0) g_listSel = 0;
    int top = max(0, g_listSel - 3);
    int y = 80, lh = 46, shown = 0;
    for (int oi = top; oi < g_orderCount && shown < 6; oi++, shown++) {
        int idx = g_order[oi]; bool sel = (oi == g_listSel);
        uint16_t col = totem_peers[idx].sos ? C_RED : (totem_peers[idx].bonded ? C_GREEN : C_TEXT);
        if (sel) {
            cv->fillSmoothRoundRect(64, y, 338, lh - 6, 8, rgb(10,28,38));
            cv->drawRoundRect(64, y, 338, lh - 6, 8, C_CYAN);
        }
        char ms[10]; snprintf(ms, 10, "%02X:%02X:%02X", totem_peers[idx].mac[3], totem_peers[idx].mac[4], totem_peers[idx].mac[5]);
        const char* nm = totem_peers[idx].name[0] ? totem_peers[idx].name : ms;
        txt(&fonts::FreeSansBold9pt7b, col, 78, y + 14, middle_left, clampName(nm, 270, &fonts::FreeSansBold9pt7b));
        drawRssiBars(366, y + 8, totem_peers[idx].rssi, sel ? C_CYAN : C_CYANDIM);
        char sub[44];
        if (totem_peers[idx].distance > 0 && gpsFixLive()) {
            if (totem_peers[idx].distance >= 1000)
                snprintf(sub, 44, "%.2f km  %s  %ddBm", totem_peers[idx].distance/1000.0f,
                         totem_dir_str(totem_peers[idx].bearing), totem_peers[idx].rssi);
            else
                snprintf(sub, 44, "%.0f m  %s  %ddBm", totem_peers[idx].distance,
                         totem_dir_str(totem_peers[idx].bearing), totem_peers[idx].rssi);
        } else snprintf(sub, 44, "%ddBm  %s", totem_peers[idx].rssi,
                        (totem_peers[idx].lat || totem_peers[idx].lon) ? (gpsFixLive() ? "" : "no-selfgps") : "no-pos");
        txt(&fonts::Font2, C_TEXTDIM, 78, y + 32, middle_left, sub);
        y += lh;
    }
    txt(&fonts::Font2, C_TEXTDIM, CX, SCRH - 44, middle_center, "A:scroll  tap:open  PWR:back");
    hudStatusBar();
}

// ───────────────────────── ecran : INFO ───────────────────────────────
void drawInfo() {
    hudFrame("PEER", C_CYAN);
    if (g_infoPeer < 0 || g_infoPeer >= totem_peer_count) { txt(&fonts::Font2, C_AMBER, CX, CY, middle_center, "no peer"); hudStatusBar(); return; }
    int i = g_infoPeer;
    char ms[18]; snprintf(ms, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
        totem_peers[i].mac[0],totem_peers[i].mac[1],totem_peers[i].mac[2],
        totem_peers[i].mac[3],totem_peers[i].mac[4],totem_peers[i].mac[5]);
    int y = 92, lh = 28;
    txt(&fonts::FreeSansBold12pt7b, totem_peers[i].bonded ? C_GREEN : C_WHITE, CX, 70, middle_center,
        clampName(totem_peers[i].name, 300, &fonts::FreeSansBold12pt7b));
    if (!totem_peers[i].active) txt(&fonts::Font2, C_AMBER, CX, 88, middle_center, "LOST");
    txtf(&fonts::Font2, C_TEXTDIM, CX, y, middle_center, "%s", ms); y += lh;
    txtf(&fonts::Font2, C_TEXT, CX, y, middle_center, "RSSI %d dBm   cat %d   hops %d", totem_peers[i].rssi, totem_peers[i].cat, totem_peers[i].hops); y += lh;
    txtf(&fonts::Font2, C_TEXT, CX, y, middle_center, "%.5f , %.5f", totem_peers[i].lat, totem_peers[i].lon); y += lh;
    if (totem_peers[i].distance > 0) {
        if (totem_peers[i].distance >= 1000)
            txtf(&fonts::FreeSansBold9pt7b, C_CYAN, CX, y, middle_center, "%.2f km  %s", totem_peers[i].distance/1000.0f, totem_dir_str(totem_peers[i].bearing));
        else
            txtf(&fonts::FreeSansBold9pt7b, C_CYAN, CX, y, middle_center, "%.0f m  %s", totem_peers[i].distance, totem_dir_str(totem_peers[i].bearing));
    }
    y += lh;
    txtf(&fonts::Font2, totem_peers[i].sos ? C_RED : C_TEXTDIM, CX, y, middle_center, "SOS %s   seen %lus",
         totem_peers[i].sos ? "YES" : "no", (millis() - totem_peers[i].last_seen)/1000);
    // boutons tactiles a y=300 (dans le disque)
    cv->fillSmoothRoundRect(70, 300, 150, 50, 10, rgb(10,30,40)); cv->drawRoundRect(70, 300, 150, 50, 10, C_CYAN);
    txt(&fonts::FreeSansBold9pt7b, C_CYAN, 145, 325, middle_center, "COMPASS");
    uint16_t bc = totem_peers[i].bonded ? C_AMBER : C_GREEN;
    cv->fillSmoothRoundRect(246, 300, 150, 50, 10, rgb(10,30,40)); cv->drawRoundRect(246, 300, 150, 50, 10, bc);
    txt(&fonts::FreeSansBold9pt7b, bc, 321, 325, middle_center, totem_peers[i].bonded ? "UNBOND" : "BOND");
    txt(&fonts::Font2, C_TEXTDIM, CX, 372, middle_center, "updn:peer  PWR:back");
    hudStatusBar();
}

// ───────────────────────── ecran : COMPASS (showcase) ─────────────────
void drawCompass() {
    uint32_t now = millis();
    hudFrame("", C_CYAN);
    bool valid = (g_infoPeer >= 0 && g_infoPeer < totem_peer_count);
    float myLat = gpsFixLive() ? gps.location.lat() : 0;
    float myLon = gpsFixLive() ? gps.location.lng() : 0;
    float pLat = valid ? totem_peers[g_infoPeer].lat : 0;
    float pLon = valid ? totem_peers[g_infoPeer].lon : 0;
    bool hasPos = (myLat || myLon) && (pLat || pLon);
    float bearing = hasPos ? totem_get_azimuth(myLat, myLon, pLat, pLon) : 0;
    float dist    = hasPos ? totem_get_distance(myLat, myLon, pLat, pLon) : 0;
    int headSrc; float devHeading = deviceHeading(&headSrc);
    bool hasHeading = (headSrc != 0);

    const int rcx = CX, rcy = 252, R = 150;

    cv->drawCircle(rcx, rcy, (int)(R*0.42f), rgb(12,34,40));
    cv->drawCircle(rcx, rcy, (int)(R*0.72f), rgb(12,34,40));
    cv->drawLine(rcx - R, rcy, rcx + R, rcy, rgb(10,26,32));
    cv->drawLine(rcx, rcy - R, rcx, rcy + R, rgb(10,26,32));

    for (int d = 0; d < 360; d += 6) {
        float sa = (d - devHeading) * DEG2RAD;
        bool major = (d % 30 == 0);
        int r0 = major ? R - 18 : R - 9;
        uint16_t tc = major ? C_CYAN : C_CYANDIM;
        cv->drawWideLine(rcx + sinf(sa)*r0, rcy - cosf(sa)*r0,
                         rcx + sinf(sa)*R,  rcy - cosf(sa)*R, major ? 2.2f : 1.2f, tc);
    }
    cv->drawCircle(rcx, rcy, R, C_CYAN);
    cv->drawCircle(rcx, rcy, R - 1, C_CYAN);

    // cardinaux a R-20 (hors des backplates de lecture) ; N rouge si cap absolu (GPS), ambre si relatif (IMU)
    const char* cn[4] = {"N","E","S","W"};
    uint16_t northCol = (headSrc == 1) ? C_RED : C_AMBER;
    for (int c = 0; c < 4; c++) {
        float ca = (c * 90.0f - devHeading) * DEG2RAD;
        int lx = rcx + (int)(sinf(ca) * (R - 20));
        int ly = rcy - (int)(cosf(ca) * (R - 20));
        txt(&fonts::FreeSansBold9pt7b, c == 0 ? northCol : C_TEXTDIM, lx, ly, middle_center, cn[c]);
    }

    if (hasPos) {
        float rel = (bearing - devHeading) * DEG2RAD;
        uint16_t nc = hasHeading ? C_GREEN : C_AMBER;
        int ax = rcx + sinf(rel) * (R - 30), ay = rcy - cosf(rel) * (R - 30);
        int bx = rcx + sinf(rel + 2.6f) * 22, by = rcy - cosf(rel + 2.6f) * 22;
        int dx = rcx + sinf(rel - 2.6f) * 22, dy = rcy - cosf(rel - 2.6f) * 22;
        cv->drawWideLine(rcx, rcy, rcx - sinf(rel)*(R - 70), rcy + cosf(rel)*(R - 70), 3, rgb(0,90,70));
        cv->fillTriangle(ax, ay, bx, by, dx, dy, nc);
        float pulse = 3 + 2 * sinf(now / 180.0f);
        cv->fillSmoothCircle(rcx + sinf(rel)*R, rcy - cosf(rel)*R, pulse, nc);
    }
    cv->fillSmoothCircle(rcx, rcy, 7, rgb(6,18,24));
    cv->drawCircle(rcx, rcy, 7, C_CYAN);

    // boite HDG (haut) : Font4 (26px) rentre dans 46px
    cv->fillSmoothRoundRect(CX - 86, 40, 172, 46, 8, rgb(8,20,26));
    cv->drawRoundRect(CX - 86, 40, 172, 46, 8, C_GRID);
    const char* srcs = headSrc == 1 ? "GPS" : headSrc == 2 ? "IMU-REL" : "N-UP";
    txtf(&fonts::Font2, hasHeading ? C_GREEN : C_AMBER, CX, 52, middle_center, "HDG  %s", srcs);
    txtf(&fonts::Font4, hasHeading ? C_WHITE : C_TEXTDIM, CX, 73, middle_center, "%03d", (int)devHeading);

    // nom cible (backplate opaque, au-dessus du cadran)
    if (valid) {
        cv->fillSmoothRoundRect(CX - 96, 92, 192, 24, 6, rgb(8,20,26));
        txt(&fonts::FreeSansBold9pt7b, C_CYAN, CX, 104, middle_center,
            clampName(totem_peers[g_infoPeer].name[0] ? totem_peers[g_infoPeer].name : "peer", 180, &fonts::FreeSansBold9pt7b));
        if (!totem_peers[g_infoPeer].active) txt(&fonts::Font2, C_AMBER, CX, 118, middle_center, "LOST");
    }
    // distance (Font7 = chiffres only -> pas d'unite dans ce champ) + BRG en Font2
    if (hasPos) {
        cv->fillSmoothRoundRect(CX - 80, 150, 160, 52, 8, rgb(8,20,26));
        if (dist >= 1000) txtf(&fonts::Font7, C_AMBER, CX, 176, middle_center, "%d.%d", (int)(dist/1000), ((int)(dist/100))%10);
        else              txtf(&fonts::Font7, C_AMBER, CX, 176, middle_center, "%d", (int)dist);
        txtf(&fonts::Font2, C_TEXTDIM, CX, 212, middle_center, "%s   BRG %03d %s",
             dist >= 1000 ? "km" : "m", (int)bearing, totem_dir_str(bearing));
    } else {
        txt(&fonts::Font2, C_AMBER, CX, 176, middle_center, "NO GPS FIX");
    }
    hudStatusBar();
    txt(&fonts::Font2, C_TEXTDIM, CX, SCRH - 44, middle_center, "A:peer  B:zero-hdg  PWR:back");
}

// ───────────────────────── ecrans secondaires ─────────────────────────
void drawDemigod() {
    hudFrame("DEMIGOD CTRL", C_AMBER);
    int y = 100;
    txtf(&fonts::Font2, C_TEXTDIM, CX, y, middle_center, "target: %s", (g_infoPeer >= 0) ? "SELECTED" : "BROADCAST"); y += 34;
    const uint8_t* c = TOTEM_DG_COLORS[totem_dg_color];
    cv->fillSmoothCircle(CX, y + 4, 12, rgb(c[0],c[1],c[2]));
    cv->drawCircle(CX, y + 4, 13, C_TEXTDIM); y += 34;
    txtf(&fonts::Font2, C_TEXTDIM, CX, y, middle_center, "COLOR %d/6", totem_dg_color + 1);
    cv->fillSmoothRoundRect(60, 300, 160, 54, 10, rgb(30,20,6)); cv->drawRoundRect(60, 300, 160, 54, 10, C_AMBER);
    txt(&fonts::FreeSansBold9pt7b, C_AMBER, 140, 327, middle_center, "FIND");
    cv->fillSmoothRoundRect(246, 300, 160, 54, 10, rgb(10,30,40)); cv->drawRoundRect(246, 300, 160, 54, 10, C_CYAN);
    txt(&fonts::FreeSansBold9pt7b, C_CYAN, 326, 327, middle_center, "COLOR");
    txt(&fonts::Font2, C_TEXTDIM, CX, 384, middle_center, "A-hold:find  B:color  PWR:back");
    hudStatusBar();
}
void drawPair() {
    hudFrame("PAIR MANAGER", C_GREEN);
    bool pairing = (millis() < totem_pair_until);
    int bonded = 0; for (int i = 0; i < totem_peer_count; i++) if (totem_peers[i].bonded) bonded++;
    if (totem_ble_active) {
        txt(&fonts::FreeSansBold9pt7b, C_AMBER, CX, 110, middle_center, "BLE ON");
        txt(&fonts::Font2, C_TEXTDIM, CX, 140, middle_center, "ESP-NOW pairing off while BLE active");
    } else {
        txt(&fonts::FreeSansBold12pt7b, pairing ? C_GREEN : C_TEXTDIM, CX, 110, middle_center, pairing ? "PAIRING ARMED" : "idle");
        if (pairing) txtf(&fonts::Font7, C_GREEN, CX, 160, middle_center, "%d", (int)((totem_pair_until - millis() + 999)/1000));
    }
    txtf(&fonts::Font2, C_TEXT, CX, 230, middle_center, "bonded peers: %d", bonded);
    uint16_t ac = totem_ble_active ? C_GRID : C_GREEN;
    cv->fillSmoothRoundRect(90, 300, 286, 54, 10, rgb(10,34,24)); cv->drawRoundRect(90, 300, 286, 54, 10, ac);
    txtf(&fonts::FreeSansBold9pt7b, ac, CX, 327, middle_center, "ARM PAIRING %ds", TOTEM_PAIR_SECS);
    txt(&fonts::Font2, C_TEXTDIM, CX, 384, middle_center, "A-hold/tap:arm  PWR:back");
    hudStatusBar();
}
void drawCaps() {
    hudFrame("CAPABILITIES", C_CYAN);
    int y = 80, shown = 0;
    for (int oi = 0; oi < g_orderCount && shown < 10; oi++, shown++) {
        int idx = g_order[oi];
        char ms[10]; snprintf(ms, 10, "%02X:%02X:%02X", totem_peers[idx].mac[3], totem_peers[idx].mac[4], totem_peers[idx].mac[5]);
        const char* nm = totem_peers[idx].name[0] ? totem_peers[idx].name : ms;
        txt(&fonts::Font2, C_TEXT, 90, y, middle_left, clampName(nm, 150, &fonts::Font2));
        txtf(&fonts::Font2, C_TEXTDIM, 250, y, middle_left, "cat %d", totem_peers[idx].cat);
        if (totem_peers[idx].bonded) txt(&fonts::Font2, C_GREEN, 360, y, middle_left, "bond");
        y += 26;
    }
    if (g_orderCount == 0) txt(&fonts::Font2, C_TEXTDIM, CX, CY, middle_center, "no peers - tap to query");
    else if (g_orderCount > 10) txtf(&fonts::Font2, C_TEXTDIM, CX, y + 4, middle_center, "+%d more", g_orderCount - 10);
    txt(&fonts::Font2, C_TEXTDIM, CX, 400, middle_center, "tap:cap-query  PWR:back");
    hudStatusBar();
}
void drawBleApp() {
    hudFrame("BLE APP LINK", C_CYAN);
    txt(&fonts::FreeSansBold12pt7b, totem_ble_active ? (totem_ble_connected?C_GREEN:C_AMBER) : C_TEXTDIM,
        CX, 130, middle_center, totem_ble_active ? (totem_ble_connected ? "APP CONNECTED" : "ADVERTISING") : "BLE OFF");
    txt(&fonts::Font2, C_TEXTDIM, CX, 168, middle_center, "impersonates Totem (svc 7913b588)");
    int pc=0,bc=0; for(int i=0;i<totem_peer_count;i++) if(totem_peers[i].active){pc++; if(totem_peers[i].bonded)bc++;}
    txtf(&fonts::Font2, C_TEXT, CX, 206, middle_center, "peers %d   bonded %d", pc, bc);
    uint16_t col = totem_ble_active ? C_RED : C_GREEN;
    cv->fillSmoothRoundRect(110, 300, 246, 54, 10, rgb(20,20,20)); cv->drawRoundRect(110, 300, 246, 54, 10, col);
    txt(&fonts::FreeSansBold9pt7b, col, CX, 327, middle_center, totem_ble_active ? "STOP BLE" : "START BLE");
    txt(&fonts::Font2, C_TEXTDIM, CX, 384, middle_center, "tap/B:toggle  PWR:back");
    hudStatusBar();
}

// ───────────────────────── init / render ──────────────────────────────
void hudInit() {
    C_BG     = rgb(5,8,12);    C_BG2    = rgb(3,5,8);
    C_CYAN   = rgb(0,224,255); C_CYANDIM= rgb(0,96,120);
    C_AMBER  = rgb(255,179,0); C_RED    = rgb(255,59,48);
    C_GREEN  = rgb(40,224,123);C_GRID   = rgb(22,58,68);
    C_TEXT   = rgb(207,239,245);C_TEXTDIM= rgb(120,150,160);
    C_WHITE  = rgb(240,250,252);

    g_spr.setPsram(true);
    g_spr.setColorDepth(16);
    g_useSprite = g_spr.createSprite(SCRW, SCRH);
    if (!g_useSprite) {                 // repli 8bpp (toujours bufferise)
        g_spr.setColorDepth(8);
        g_useSprite = g_spr.createSprite(SCRW, SCRH);
    }
    cv = g_useSprite ? (LovyanGFX*)&g_spr : (LovyanGFX*)&M5.Display;
    Serial.printf("[HUD] sprite=%s psramFree=%u\n", g_useSprite ? "OK" : "FAIL(direct)", ESP.getFreePsram());
}

static uint32_t g_lastDraw = 0;
void hudRender() {
    uint32_t now = millis();
    if (now - g_lastDraw < 45) return;
    g_lastDraw = now;
    if (now < totem_flash_until) {
        cv->fillScreen(totem_flash_color);
        if (g_useSprite) g_spr.pushSprite(0, 0);
        return;
    }
    switch (g_screen) {
        case SCR_SPLASH:  drawSplash();  break;
        case SCR_MENU:    drawMenu();    break;
        case SCR_SCANNER: drawScanner(); break;
        case SCR_INFO:    drawInfo();    break;
        case SCR_COMPASS: drawCompass(); break;
        case SCR_DEMIGOD: drawDemigod(); break;
        case SCR_PAIR:    drawPair();    break;
        case SCR_CAPS:    drawCaps();    break;
        case SCR_BLEAPP:  drawBleApp();  break;
    }
    if (g_useSprite) g_spr.pushSprite(0, 0);
}

// ───────────────────────── machine a etats ────────────────────────────
int firstPeerWithPos() {
    for (int oi = 0; oi < g_orderCount; oi++) {
        int idx = g_order[oi];
        if (totem_peers[idx].lat || totem_peers[idx].lon) return idx;
    }
    return (g_orderCount > 0) ? g_order[0] : -1;
}
void cycleInfoPeer(int dir) {
    if (g_orderCount == 0) return;
    int cur = 0;
    for (int oi = 0; oi < g_orderCount; oi++) if (g_order[oi] == g_infoPeer) { cur = oi; break; }
    cur = (cur + dir + g_orderCount) % g_orderCount;
    g_infoPeer = g_order[cur];
}
void infoToggleBond() {
    if (g_infoPeer < 0) return;
    totem_peers[g_infoPeer].bonded = !totem_peers[g_infoPeer].bonded;
    if (totem_peers[g_infoPeer].bonded) totem_add_espnow_peer(totem_peers[g_infoPeer].mac);
    else esp_now_del_peer(totem_peers[g_infoPeer].mac);
    totem_save_bonds();
}

void appUpdate() {
    rebuildOrder();
    uint32_t now = millis();

    // annulation du find-flash par n'importe quelle action (anti-takeover)
    if (now < totem_flash_until) {
        if (g_actBack||g_actSelect||g_actNext||g_actPrev||g_actAux||g_actEnterSwipe||g_tapX>=0) totem_flash_until = 0;
        g_actNext=g_actPrev=g_actSelect=g_actBack=g_actAux=g_actEnterSwipe=false; g_tapX=g_tapY=-1;
    }

    switch (g_screen) {
    case SCR_SPLASH:
        if (now > g_splashUntil || g_actSelect || g_actEnterSwipe || g_tapX >= 0) g_screen = SCR_MENU;
        break;

    case SCR_MENU:
        if (g_actNext) g_menuSel = (g_menuSel + 1) % MENU_N;
        if (g_actPrev || g_actAux) g_menuSel = (g_menuSel - 1 + MENU_N) % MENU_N;
        if (g_tapX >= 60 && g_tapX <= 406) {
            for (int i = 0; i < MENU_N; i++)
                if (abs(g_tapY - g_menuRowY[i]) <= 17) { g_menuSel = i; g_actSelect = true; break; }
        }
        if (g_actSelect || g_actEnterSwipe) {
            switch (g_menuSel) {
                case 0: g_listSel = 0; g_screen = SCR_SCANNER; break;
                case 1: g_infoPeer = firstPeerWithPos(); g_compassBack = SCR_MENU; g_screen = SCR_COMPASS; break;
                case 2: spoof_mode = !spoof_mode;
                        if (spoof_mode && gpsFixLive()) { spoof_lat = gps.location.lat(); spoof_lon = gps.location.lng(); }
                        break;
                case 3: g_screen = SCR_DEMIGOD; break;
                case 4: g_screen = SCR_PAIR; break;
                case 5: totem_send_cap_query(); g_screen = SCR_CAPS; break;
                case 6: totemBleToggle(); g_screen = SCR_BLEAPP; break;
                case 7: totem_sos = !totem_sos; break;
            }
        }
        break;

    case SCR_SCANNER:
        if (g_actNext) g_listSel++;
        if (g_actPrev || g_actAux) g_listSel--;
        if (g_listSel >= g_orderCount) g_listSel = max(0, g_orderCount - 1);
        if (g_listSel < 0) g_listSel = 0;
        if (g_tapX >= 0 || g_actSelect || g_actEnterSwipe) {
            if (g_orderCount > 0) { g_infoPeer = g_order[g_listSel]; g_screen = SCR_INFO; }
        }
        if (g_actBack) g_screen = SCR_MENU;
        break;

    case SCR_INFO:
        if (g_actBack) g_screen = SCR_SCANNER;
        if (g_actNext) cycleInfoPeer(+1);
        if (g_actPrev) cycleInfoPeer(-1);
        if (g_actSelect || g_actEnterSwipe) { g_compassBack = SCR_INFO; g_screen = SCR_COMPASS; }
        if (g_actAux) infoToggleBond();
        if (g_tapY >= 300 && g_tapY <= 354) {
            if (g_tapX >= 70 && g_tapX <= 220) { g_compassBack = SCR_INFO; g_screen = SCR_COMPASS; }
            else if (g_tapX >= 246 && g_tapX <= 396) infoToggleBond();
        }
        break;

    case SCR_COMPASS:
        if (g_actBack) g_screen = g_compassBack;
        if (g_actSelect) imuCalibrateNorth();   // B-click = zero-hdg
        if (g_actNext) cycleInfoPeer(+1);
        if (g_actPrev) cycleInfoPeer(-1);
        break;

    case SCR_DEMIGOD:
        if (g_actBack) g_screen = SCR_MENU;
        if (g_actAux)  totem_send_dg_find(TOTEM_DG_FIND_SECS, (g_infoPeer >= 0) ? totem_peers[g_infoPeer].mac : nullptr);
        if (g_actSelect) totem_dg_color = (totem_dg_color + 1) % 6;
        if (g_tapX >= 60 && g_tapX <= 406 && g_tapY >= 300 && g_tapY <= 354) {
            if (g_tapX < 233) totem_send_dg_find(TOTEM_DG_FIND_SECS, (g_infoPeer >= 0) ? totem_peers[g_infoPeer].mac : nullptr);
            else totem_dg_color = (totem_dg_color + 1) % 6;
        }
        break;

    case SCR_PAIR:
        if (g_actBack) g_screen = SCR_MENU;
        if (!totem_ble_active &&
            (g_actAux || g_actSelect || (g_tapX >= 90 && g_tapX <= 376 && g_tapY >= 300 && g_tapY <= 354))) {
            totem_pair_until = now + TOTEM_PAIR_SECS * 1000; totem_bond_latched = false;
        }
        break;

    case SCR_CAPS:
        if (g_actBack) { totem_cap_nonce = 0; g_screen = SCR_MENU; }
        if (g_actAux || g_actSelect || g_tapX >= 0) totem_send_cap_query();
        break;

    case SCR_BLEAPP:
        if (g_actBack) g_screen = SCR_MENU;
        if (g_actSelect || (g_tapX >= 110 && g_tapX <= 356 && g_tapY >= 300 && g_tapY <= 354)) totemBleToggle();
        break;
    }
}
