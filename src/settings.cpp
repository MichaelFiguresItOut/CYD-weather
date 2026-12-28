// ---------------------------------------------------------------------------
//  SETTINGS screen — modal, full-screen. Entry: the "SETTINGS" button on
//  the THEME picker's top bar (touch.cpp routes the tap here).
//
//  Pages (row-tap navigation, every page has "< BACK"):
//    MAIN         – APPEARANCE / LOCATION / WI-FI / STATIONS + the red POWER
//                   pill (top-right header slot): confirmation page, then
//                   clean shutdown into deep sleep (powerOffBoard below)
//    APPEARANCE   – theme (cycles 4), °F/°C, 12/24 h, date format
//    LOCATION     – current location (display), ADD LOCATION (QWERTY +
//                   geocode lookup), SAVE CURRENT + the up-to-3 saved
//                   location profiles (Phase 7: restore one, clear one
//                   with confirmation), time zone (display only: the zone
//                   follows the location, resolved on each weather fetch;
//                   the coordinates are tracked internally for the weather
//                   data but no longer displayed)
//    POSTAL       – location lookup (postal code or city): searching
//                   status (OPEN-METEO / NOMINATIM), then results (tap one
//                   to apply) or a no-match / failure message
//    WIFI         – current network, network scan, manual SSID entry,
//                   radio on/off, restore build-time network
//    SCAN         – scan results (tap to join, keyboardQwerty password)
//    STATIONS     – NWS station (Phase 3/4): preferred station + automatic
//                   backup list, and the SCAN lookup (nearest stations
//                   with distance + latest-observation freshness)
//    CONFIRM      – CLEAR / RESET confirmation (LOCATION / WI-FI /
//                   profile): < BACK cancels, the red button performs the
//                   reset and returns to the settings page
//
//  "< BACK" on MAIN returns to the THEME picker (the picker's own "< BACK"
//  then goes to the dashboard). All changes persist immediately via the
//  save*() functions in config.cpp — no Apply step.
//
//  While settingsActive() is true the main loop does not repaint the
//  dashboard (main.cpp guard), so nothing here touches the main display;
//  the dashboard is repainted by the picker's BACK handler when the user
//  leaves.
//
//  Geometry: 320x240 landscape, built-in fonts 1-3, LovyanGFX 1.3 API
//  (setTextSize + textWidth without the built-in-font argument).
// ---------------------------------------------------------------------------
#include "settings.h"
#include "touch.h"

#include <WiFi.h>
#include <esp_sleep.h>   // esp_deep_sleep_start() (POWER button)
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <math.h>

#include "config.h"
#include "display.h"
#include "geocode.h"
#include "picker.h"
#include "keyboard.h"
#include "local_config.h"
#include "theme_ids.h"
#include "wifi_conn.h"
#include "nws_station.h"
#include "time_util.h"   // ntpIsSynced()
#include "weather.h"
#include "dog_image.h"   // TEMP RANGES outfit preview (loadDogImage + row composite)
#include "profile.h"
#include "led_status.h"

namespace {

enum Page { PAGE_MAIN, PAGE_APPEARANCE, PAGE_WEATHER, PAGE_WIFI,
            PAGE_SCAN, PAGE_POSTAL, PAGE_STATIONS,
            PAGE_STN_SCAN, PAGE_CONFIRM, PAGE_RESTORE,
            PAGE_TEMP };

// --- Geometry (320x240) ------------------------------------------------
constexpr int HDR_H      = 26;    // blue header bar
constexpr int BTN_BACK_X = 2,  BTN_BACK_W = 58, BTN_H = 22;   // "< BACK"
constexpr int BTN_NEXT_X = 260, BTN_NEXT_W = 58;              // ">"  (SCAN page, fixed slot)
constexpr int BTN_PREV_X = BTN_NEXT_X - BTN_NEXT_W - 4;       // "<"  (SCAN page, just left of ">")
constexpr int ROW_X      = 4, ROW_W = 312;
constexpr int ROW_Y0     = 34, ROW_H = 36, ROW_GAP = 3;        // up to 5 rows
// Red CLEAR / RESET button (bottom of the LOCATION / WI-FI pages and the
// confirmation page): full width, fixed height.
constexpr int RESET_BTN_H  = 28;
// LOCATION page layout (the old SAVE LOCATIONS page is merged in):
// the CURRENT LOCATION display, the ADD LOCATION + SAVE CURRENT
// buttons, the three one-line profile rows (Phase 7), the red
// CLEAR / RESET button and the bottom status line (the pending
// profile result message or the resolved timezone name). The
// coordinates are tracked internally (weather data) but no longer
// displayed.
constexpr int LOC_CURR_Y   = 32;   // "CURRENT LOCATION" label top
constexpr int LOC_VAL_Y    = 46;   // location value top (size 2)
constexpr int LOC_ADD_Y    = 66;   // ADD LOCATION button top
constexpr int LOC_SAVE_Y   = 92;   // SAVE CURRENT button top (Phase 7)
constexpr int LOC_BTN_H    = 22;   // height of both location buttons
constexpr int PROF_ROW_Y0  = 116;  // first profile row top
constexpr int PROF_ROW_H   = 20;   // profile row height (one line)
constexpr int PROF_GAP     = 4;    // spacing between profile rows
constexpr int PROF_LEFT_W  = 234;  // RESTORE area (75 % of the 312 px row)
constexpr int LOC_MSG_Y    = 220;  // bottom status line (MC_DATUM center y)
// The WI-FI page uses compact rows (no footer) so the red reset button
// fits at the bottom of the 240 px screen.
constexpr int WIFI_ROW_Y0  = 66;
constexpr int WIFI_ROW_H   = 32;
constexpr int WIFI_ROW_GAP = 2;
// TEMP RANGES page (5th main row): three band sliders per page (six
// bands) + a RESTORE DEFAULTS button + the footer. A slider's value is
// the band's max °F (feels <= value); the bands stay ascending with at
// least 1° apart and everything above MILD WARM's limit is HOT.
constexpr int TMP_ROW_H     = 50;    // row: name + limit on top, slider below
constexpr int TMP_ROW_GAP   = 4;
constexpr int TMP_ROW_Y0    = 30;
constexpr int TMP_NAME_H    = 21;    // top strip of a row: name tap zone (preview)
constexpr int TMP_TRACK_Y   = 24;    // track top, relative to the row top
constexpr int TMP_TRACK_H   = 10;
constexpr int TMP_TRACK_L   = 14, TMP_TRACK_R = 306;   // track extents
constexpr int TMP_KNOB_L    = 22, TMP_KNOB_R = 298;    // knob-centre range
constexpr int TMP_RESTORE_Y = 192, TMP_RESTORE_H = 28; // RESTORE DEFAULTS button

constexpr int SCAN_PER_PAGE = 4;    // networks per SCAN page (row 5 = RESCAN)
constexpr int STN_PER_PAGE  = 4;    // stations per STATIONS page (row 5 = REFRESH)
constexpr int STN_MAX       = 15;   // matches the nws_station parse cap
constexpr int GEO_PER_PAGE  = 5;    // location search results per page
constexpr int GEO_LIST_MAX  = 20;   // search results fetched (paged at GEO_PER_PAGE)
// Stored scan results (paginated). The ESP32 keeps every AP the passive
// pass sees; this is how many we copy out of it — 20 was not enough in a
// busy area and the user's own (weaker or later-channel) network was cut
// off the list.
constexpr int SCAN_LIST_MAX = 40;
constexpr int WIFI_SSID_MAX = 31;
constexpr int WIFI_MIN_RSSI = -90;  // weak-but-present APs still show (phones list to ~-90); below is noise

// Colors (displayed values; C() maps them to this inverted panel's code
// space). Page background is dark so the white rows and the light footer
// text keep good contrast; text that sits directly on colBg uses colBgTxt.
const uint16_t colBg     = C(0x24, 0x31, 0x42);
const uint16_t colHeader = C(0x2f, 0x7d, 0xc9);
const uint16_t colRowBg  = C(0xFF, 0xFF, 0xFF);
const uint16_t colRowSel = C(0xd9, 0xec, 0xff);
const uint16_t colRowBd  = C(0xc9, 0xd2, 0xdc);
const uint16_t colBtnBg  = C(0xff, 0xd1, 0x66);   // "< BACK" – accent (picker yellow)
const uint16_t colBtnBd  = C(0x9a, 0x74, 0x14);
const uint16_t colBtnTxt = C(0x14, 0x14, 0x14);
const uint16_t colNextBg = C(0xFF, 0xFF, 0xFF);
const uint16_t colNextBd = C(0xc9, 0xd2, 0xdc);
const uint16_t colText   = C(0x17, 0x22, 0x2e);
const uint16_t colDim    = C(0x66, 0x75, 0x86);
const uint16_t colBgTxt  = C(0xf0, 0xf4, 0xf8);   // light text on dark page bg
const uint16_t colHint   = C(0xa9, 0xb9, 0xcc);   // footer hint on dark bg
const uint16_t colWarn   = C(0xd4, 0x55, 0x00);
const uint16_t colDanger   = C(0xc8, 0x2a, 0x2a);   // red CLEAR / RESET buttons
const uint16_t colDangerBd = C(0x74, 0x15, 0x15);

// Screen state
int  page = PAGE_MAIN;
int  sGrid = 0;               // highlighted row (per page)
bool sActive = false;
int  scanPage = 0;            // SCAN list page
// TEMP RANGES page state
int  tempPage    = 0;         // 0: EXTREME COLD..COLD, 1: COOL..MILD WARM
int  tempDrag    = -1;        // band index (0..5) being dragged, -1 = none
int  tempPreview = -1;        // band index whose outfit is previewed, -1 = none
bool tempPreviewOk = false;   // preview image loaded (false = show message)
char savedSsid[WIFI_SSID_MAX + 1] = "";
int  netCount = 0;
WifiScanItem nets[SCAN_LIST_MAX];
bool scanning = false;
char wifiMsg[48] = "";        // transient status ("JOINING...", "FAILED", ...)
// What the confirmation page (PAGE_CONFIRM) is asking about: which section
// the red CLEAR / RESET button would clear (RT_PROFILE: Phase 7, erase one
// saved profile; profClearIdx names the slot) — or RT_POWER: confirm the
// board shutdown (the POWER pill on the MAIN page).
enum ResetTarget { RT_NONE, RT_LOCATION, RT_WIFI, RT_PROFILE, RT_POWER };
int  resetTarget = RT_NONE;
int  profClearIdx = -1;        // profile slot the CLEAR confirmation is about
char profMsg[48] = "";         // LOCATION page bottom status line (result)
bool profMsgGood = false;      // result line color (true = neutral)
// RESTORE page (transient, after a tap on a saved profile row): the
// centered status line while the tapped profile is applied + the weather
// is refetched — same pattern as the ADD LOCATION status lines
// (RST_SEARCHING = in progress, RST_MSG = terminal message).
enum RstPhase { RST_SEARCHING, RST_MSG };
RstPhase rstPhase = RST_MSG;
char restoreMsg[48] = "";
bool rstMsgGood = false;       // terminal line color (true = neutral)
GeoResult geoResults[GEO_LIST_MAX];  // location search results (all pages)
int  geoCount = 0;
int  geoPage = 0;                    // location results list page
// POSTAL page phase: the page stays up through the whole lookup —
// searching (service named), results, or a terminal message.
enum PostalPhase { PP_SEARCHING, PP_RESULTS, PP_MSG };
PostalPhase postalPhase = PP_MSG;
char postalMsg[48] = "";
// PP_MSG color override: true = neutral (a successful Phase 6 station-
// update outcome); false = the warn color (failures / no-station messages).
bool postalMsgGood = false;
// STATIONS page state (Phase 3, NWS observation-station discovery). Same
// pattern as POSTAL: the page stays up through the lookup. Latest
// observations are fetched per page (up to STN_PER_PAGE requests) when the
// page is shown, so paging stays fast and request counts stay bounded.
enum StnPhase { STN_SEARCHING, STN_RESULTS, STN_MSG };
StnPhase stnPhase = STN_MSG;
char stnMsg[48] = "";
NwsStation stn[STN_MAX];
int  stnCount = 0;
int  stnPage = 0;
void drawStnScan();   // used by draw() before its definition below

// LovyanGFX 1.3: textWidth() no longer takes a built-in font number —
// measure with the text style (same pattern as the rest of the codebase).
int txtW(const char* s, int size) {
  tft.setTextSize((float)size);
  return (int)tft.textWidth(s);
}

// Fit s into maxPx by trimming leading characters (keyboard-style).
void fitText(const char* s, int size, int maxPx, char* out, int outLen) {
  if (txtW(s, size) <= maxPx) { snprintf(out, outLen, "%s", s); return; }
  size_t start = 0, n = strlen(s);
  while (start < n && txtW(s + start, size) > maxPx) start++;
  snprintf(out, outLen, "%s", s + start);
}

// Cut s from the end so it fits maxPx at the given size (long SSIDs, etc.).
// The loop must measure the shrinking PREFIX, not the original string
// (measuring `s` keeps the condition constant and truncates to "").
void truncText(const char* s, int size, int maxPx, char* out, int outLen) {
  if (txtW(s, size) <= maxPx) { snprintf(out, outLen, "%s", s); return; }
  char tmp[81];
  size_t n = strnlen(s, 80);
  while (n > 0) {
    snprintf(tmp, sizeof(tmp), "%.*s", (int)n, s);
    if (txtW(tmp, size) <= maxPx) break;
    n--;
  }
  snprintf(out, outLen, "%.*s", (int)n, s);
}

void setStatus(const char* s) { snprintf(wifiMsg, sizeof(wifiMsg), "%s", s); }

// Wi-Fi status line: transient message wins while set — paired with the
// live SSID while connected ("MyNet · CONNECTED") so a successful join or
// restore names the network it landed on; else the live state.
void statusText(char* out, int n) {
  if (wifiMsg[0]) {
    if (WiFi.status() == WL_CONNECTED)
      snprintf(out, n, "%s \xC2\xB7 %s", WiFi.SSID().c_str(), wifiMsg);
    else
      snprintf(out, n, "%s", wifiMsg);
    return;
  }
  if (scanning)   { snprintf(out, n, "SCANNING..."); return; }
  if (WiFi.status() == WL_CONNECTED) { snprintf(out, n, "%s", WiFi.SSID().c_str()); return; }
  snprintf(out, n, "OFFLINE");
}

int scanPageCount() {
  int p = (netCount + SCAN_PER_PAGE - 1) / SCAN_PER_PAGE;
  return (p < 1) ? 1 : p;
}
int geoPageCount() {
  int p = (geoCount + GEO_PER_PAGE - 1) / GEO_PER_PAGE;
  return (p < 1) ? 1 : p;
}

// --- Drawing -----------------------------------------------------------

// Top-right pills: hasNext = ">" (TZ/SCAN page next), hasPrev = "<" just to
// its left (page previous); action = an accent pill in the ">" slot.
// hasNext/action are never both true. The pill slots stay at fixed x
// positions on every page — only their presence varies.
void drawHeader(const char* title, bool hasNext, const char* action = nullptr,
                bool hasPrev = false) {
  tft.fillRect(0, 0, 320, HDR_H, colHeader);
  tft.fillRoundRect(BTN_BACK_X, 2, BTN_BACK_W, BTN_H, 5, colBtnBg);
  tft.drawRoundRect(BTN_BACK_X, 2, BTN_BACK_W, BTN_H, 5, colBtnBd);
  if (hasNext) {
    tft.fillRoundRect(BTN_NEXT_X, 2, BTN_NEXT_W, BTN_H, 5, colNextBg);
    tft.drawRoundRect(BTN_NEXT_X, 2, BTN_NEXT_W, BTN_H, 5, colNextBd);
  } else if (action && action[0]) {
    tft.fillRoundRect(BTN_NEXT_X, 2, BTN_NEXT_W, BTN_H, 5, colBtnBg);
    tft.drawRoundRect(BTN_NEXT_X, 2, BTN_NEXT_W, BTN_H, 5, colBtnBd);
  }
  if (hasPrev) {
    tft.fillRoundRect(BTN_PREV_X, 2, BTN_NEXT_W, BTN_H, 5, colNextBg);
    tft.drawRoundRect(BTN_PREV_X, 2, BTN_NEXT_W, BTN_H, 5, colNextBd);
  }
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(1);
  tft.setTextColor(colBtnTxt);
  tft.drawString("< BACK", BTN_BACK_X + BTN_BACK_W / 2, 13);
  if (hasNext) {
    tft.setTextSize(2);
    tft.setTextColor(colHeader);
    tft.drawString(">", BTN_NEXT_X + BTN_NEXT_W / 2, 12);
  } else if (action && action[0]) {
    tft.setTextSize(1);
    tft.setTextColor(colBtnTxt);
    tft.drawString(action, BTN_NEXT_X + BTN_NEXT_W / 2, 13);
  }
  if (hasPrev) {
    tft.setTextSize(2);
    tft.setTextColor(colHeader);
    tft.drawString("<", BTN_PREV_X + BTN_NEXT_W / 2, 12);
  }
  // Title: centered in the pill-free gap, auto-shrunk (the keyboard header
  // does the same) so long titles like "WI-FI SCAN (2.4GHz only)" stay clear
  // of "< BACK" and the page arrows.
  int l = BTN_BACK_X + BTN_BACK_W + 4;
  int rr = hasPrev ? (BTN_PREV_X - 4)
           : (hasNext || (action && action[0])) ? (BTN_NEXT_X - 4)
           : 316;
  int tw = txtW(title, 2);
  float ts = (tw > rr - l) ? (float)(rr - l) * 2.0f / (float)tw : 2.0f;
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(ts);
  tft.setTextColor(C(0xFF, 0xFF, 0xFF));
  tft.drawString(title, (l + rr) / 2, 13);
}

// Bottom line: dim hint (left) + Wi-Fi status (right).
void drawFooter(const char* hint) {
  char st[64];
  statusText(st, sizeof(st));
  char fit[40];
  fitText(st, 1, 110, fit, sizeof(fit));
  tft.setTextSize(1);
  tft.setTextColor(colHint);
  tft.setTextDatum(TL_DATUM);
  tft.drawString(hint, 8, 226);
  tft.setTextDatum(TR_DATUM);
  tft.drawString(fit, 312, 226);
}

void drawRow(int i, const char* a, const char* b, bool sel) {
  int y = ROW_Y0 + i * (ROW_H + ROW_GAP);
  tft.fillRoundRect(ROW_X, y, ROW_W, ROW_H, 6, sel ? colRowSel : colRowBg);
  tft.drawRoundRect(ROW_X, y, ROW_W, ROW_H, 6, colRowBd);
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(2);
  tft.setTextColor(colText);
  tft.drawString(a, ROW_X + 10, y + 6);
  tft.setTextSize(1);
  tft.setTextColor(colDim);
  tft.drawString(b, ROW_X + 10, y + 22);
  if (sel) {
    tft.setTextColor(colHeader);
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(2);
    tft.drawString(">", 296, y + ROW_H / 2);
  }
}

// y < 0 / default h: the standard row i geometry (ROW_Y0 stride). The
// compact WI-FI rows pass explicit y + WIFI_ROW_H.
void drawListRow(int i, const char* l, const char* value, bool sel, bool warn = false,
                 int y = -1, int h = ROW_H) {
  if (y < 0) y = ROW_Y0 + i * (ROW_H + ROW_GAP);
  tft.fillRoundRect(ROW_X, y, ROW_W, h, 6, sel ? colRowSel : colRowBg);
  tft.drawRoundRect(ROW_X, y, ROW_W, h, 6, colRowBd);
  // Left label: size 2 when it fits, else size 1, cut from the END to stay
  // clear of the right-side value (long SSIDs, tz names). TL_DATUM at a
  // fixed inset — an MC_DATUM at x=14 would center the text on the row's
  // left edge and clip half of every glyph.
  char lab[48];
  int sz = (txtW(l, 2) <= 180) ? 2 : 1;
  if (sz == 2) snprintf(lab, sizeof(lab), "%s", l);
  else         truncText(l, 1, 205, lab, sizeof(lab));
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(sz);
  tft.setTextColor(warn ? colWarn : colText);
  tft.drawString(lab, ROW_X + 10, y + (h == ROW_H ? (sz == 2 ? 7 : 10)
                                                  : (sz == 2 ? 6 : 9)));
  if (value && value[0]) {
    char val[48];
    int vMax = 308 - (ROW_X + 10 + txtW(lab, sz)) - 8;
    if (vMax < 40) vMax = 40;
    truncText(value, 1, vMax, val, sizeof(val));
    tft.setTextDatum(TR_DATUM);
    tft.setTextSize(1);
    tft.setTextColor(colDim);
    tft.drawString(val, 308, y + (h == ROW_H ? 10 : 9));
  }
}

// WI-FI page compact rows: top edge of row i (1..4) and the row under y.
int wifiRowY(int i) { return WIFI_ROW_Y0 + (i - 1) * (WIFI_ROW_H + WIFI_ROW_GAP); }
int wifiRowAt(int16_t y) {
  if (y < WIFI_ROW_Y0) return -1;
  int d   = y - WIFI_ROW_Y0;
  int i   = d / (WIFI_ROW_H + WIFI_ROW_GAP);
  int rem = d % (WIFI_ROW_H + WIFI_ROW_GAP);
  if (i < 0 || i > 3 || rem >= WIFI_ROW_H) return -1;
  return i + 1;
}

// Top edge of the red CLEAR / RESET button on the current page (-1: none).
int resetBtnY() {
  switch (page) {
    case PAGE_WEATHER:   // LOCATION: the profile rows end at 184
      return 186;
    case PAGE_WIFI:      // compact rows end at 200 (no footer on this page)
      return 204;
    case PAGE_CONFIRM:
      return 180;
    default:
      return -1;
  }
}

// Red CLEAR / RESET button: full-width red pill with a centred label. Same
// look on the two settings pages and the confirmation page (where it is
// labelled "RESET / CLEAR").
void drawResetButton(const char* label) {
  int y = resetBtnY();
  if (y < 0) return;
  tft.fillRoundRect(ROW_X, y, ROW_W, RESET_BTN_H, 6, colDanger);
  tft.drawRoundRect(ROW_X, y, ROW_W, RESET_BTN_H, 6, colDangerBd);
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(2);
  tft.setTextColor(C(0xFF, 0xFF, 0xFF));
  tft.drawString(label, ROW_X + ROW_W / 2, y + RESET_BTN_H / 2);
}

void draw();   // the page dispatcher (defined below; tempDragTo redraws)

// --- TEMP RANGES (PAGE_TEMP) ---------------------------------------------
// The dog-outfit temperature bands: one slider per band, its value the
// band's max °F (feels <= value). Tapping the band name opens the full
// screen outfit preview (drawTempPreview); dragging the track moves the
// limit (clamped against the neighbours, see tempBandRange) and the value
// is saved on release (settingsDragEnd -> saveTempRanges). HOT has no
// slider: it is everything above MILD WARM's limit.
static const char* const kTempName[6] = {
  "EXTREME COLD", "VERY COLD", "COLD", "COOL", "MILD COOL", "MILD WARM" };
static const char* const kTempFile[6] = {
  "extreme_cold.png", "very_cold.png", "cold.png", "cool.png",
  "mild_cool.png", "mild_warm.png" };
static uint8_t UserSettings::* const kTempField[6] = {
  &UserSettings::tempExtremeColdMaxF, &UserSettings::tempVeryColdMaxF,
  &UserSettings::tempColdMaxF,        &UserSettings::tempCoolMaxF,
  &UserSettings::tempMildCoolMaxF,    &UserSettings::tempMildWarmMaxF };

int tempRowY(int i) { return TMP_ROW_Y0 + i * (TMP_ROW_H + TMP_ROW_GAP); }

// Knob-centre pixel for a limit value and its inverse: the knob sweeps
// TMP_KNOB_L..TMP_KNOB_R over TEMP_MIN_F..TEMP_MAX_F.
int tempKnobX(int v) {
  return TMP_KNOB_L + (TMP_KNOB_R - TMP_KNOB_L) * (v - TEMP_MIN_F) /
         (TEMP_MAX_F - TEMP_MIN_F);
}
int tempValueAtX(int x) {
  int v = (x - TMP_KNOB_L) * (TEMP_MAX_F - TEMP_MIN_F) / (TMP_KNOB_R - TMP_KNOB_L)
          + TEMP_MIN_F;
  if (v < TEMP_MIN_F) v = TEMP_MIN_F;
  if (v > TEMP_MAX_F) v = TEMP_MAX_F;
  return v;
}

// Drag range of band b: above the previous band's limit + 1 and below the
// next band's limit - 1, so the bands stay ascending with at least 1°
// apart (the ordering constraint from the spec).
void tempBandRange(int b, int& lo, int& hi) {
  lo = (b > 0) ? (int)(userSettings.*kTempField[b - 1]) + 1 : TEMP_MIN_F;
  hi = (b < 5) ? (int)(userSettings.*kTempField[b + 1]) - 1 : TEMP_MAX_F;
}

// Set the dragged band's limit to the x position, clamped to its drag
// range. Redraws only when the value actually changes.
void tempDragTo(int x) {
  const int b = tempDrag;
  if (b < 0) return;
  int v = tempValueAtX(x);
  int lo, hi;
  tempBandRange(b, lo, hi);
  if (v < lo) v = lo;
  if (v > hi) v = hi;
  if ((int)(userSettings.*kTempField[b]) != v) {
    userSettings.*kTempField[b] = (uint8_t)v;
    draw();
  }
}

void drawTempRow(int b, int y) {
  tft.fillRoundRect(ROW_X, y, ROW_W, TMP_ROW_H, 6, colRowBg);
  tft.drawRoundRect(ROW_X, y, ROW_W, TMP_ROW_H, 6, colRowBd);
  const uint8_t& v = userSettings.*kTempField[b];
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(2);
  tft.setTextColor(colText);
  tft.drawString(kTempName[b], 14, y + 7);
  // The limit is stored in °F (0–110); shown in the active unit, the
  // same convention as the dashboard temps (tempForDisplay / tempUnitChar).
  char val[12];
  snprintf(val, sizeof(val), "%.1f %s", tempForDisplay((float)v),
           tempUnitChar());
  tft.setTextDatum(TR_DATUM);
  tft.setTextColor(colDim);
  tft.drawString(val, 306, y + 7);
  // Slider: light groove, blue fill up to the knob, white knob.
  const int ty = y + TMP_TRACK_Y;
  const int gx = TMP_TRACK_L + 2, gw = TMP_TRACK_R - TMP_TRACK_L - 4;
  tft.fillRoundRect(gx, ty + 2, gw, TMP_TRACK_H - 4, 3, colRowSel);
  const int kx = tempKnobX(v);
  if (kx > TMP_KNOB_L) tft.fillRect(gx, ty + 2, kx - gx, TMP_TRACK_H - 4, colHeader);
  tft.fillRoundRect(kx - 6, ty - 3, 12, TMP_TRACK_H + 6, 3, colRowBg);
  tft.drawRoundRect(kx - 6, ty - 3, 12, TMP_TRACK_H + 6, 3, colHeader);
}

void drawTempRanges() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  drawHeader("TEMP RANGES", tempPage < 1, nullptr, tempPage > 0);
  for (int i = 0; i < 3; i++)
    drawTempRow(tempPage * 3 + i, tempRowY(i));
  tft.fillRoundRect(ROW_X, TMP_RESTORE_Y, ROW_W, TMP_RESTORE_H, 6, colBtnBg);
  tft.drawRoundRect(ROW_X, TMP_RESTORE_Y, ROW_W, TMP_RESTORE_H, 6, colBtnBd);
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(1);
  tft.setTextColor(colBtnTxt);
  tft.drawString("RESTORE DEFAULTS", ROW_X + ROW_W / 2, TMP_RESTORE_Y + TMP_RESTORE_H / 2);
  drawFooter("DRAG - TAP NAME FOR DOG");
}

// Full screen preview of the tapped band's outfit (drawn when
// tempPreview >= 0): the band's non-_sun outfit scaled into the box below
// the title on a white card. The dog buffers hold at most the 96x128
// corner-zone downscale (loadDogImage), so this is a nearest-neighbour
// upscale of that — the same row composite drawDogBox() uses, with a
// solid white background. Any tap closes the preview (handleTap), which
// reloads the dashboard outfit.
void drawTempPreview() {
  tft.fillRect(0, 0, 320, 240, colBg);
  const int b = tempPreview;
  char title[48];
  // Band limit in the active unit (stored in °F, like the sliders).
  snprintf(title, sizeof(title), "%s - %.1f %s AND BELOW", kTempName[b],
           tempForDisplay((float)(userSettings.*kTempField[b])),
           tempUnitChar());
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(txtW(title, 2) <= 304 ? 2 : 1);
  tft.setTextColor(colBgTxt);
  tft.drawString(title, 160, 22);
  if (!tempPreviewOk) {
    tft.setTextSize(2);
    tft.setTextColor(colWarn);
    tft.drawString("IMAGE UNAVAILABLE", 160, 120);
    drawFooter("TAP ANYWHERE TO GO BACK");
    return;
  }
  const int w = dogWidth(), h = dogHeight();
  const int by = 44, bw = 280, bh = 168;            // image box
  int dw = w, dh = h;
  const int sx = (bw * 1000) / w, sy = (bh * 1000) / h;
  const int s = (sx < sy) ? sx : sy;                // fit, keep aspect
  if (s != 1000) { dw = (w * s) / 1000; dh = (h * s) / 1000; }
  const int px = (320 - dw) / 2, py = by + (bh - dh) / 2;
  tft.fillRect(px, py, dw, dh, C(0xFF, 0xFF, 0xFF));   // white card
  static uint16_t row[128];    // >= kMaxW (96) full-res pixels
  static uint16_t hrow[128];
  for (int i = 0; i < dh; i++) {
    const int imgRow = (i * h) / dh;                // nearest-neighbour row
    int x0, x1;
    if (!dogRowSpan(imgRow, x0, x1)) continue;      // transparent: card stays
    compositeRow(imgRow, 255, 255, 255, row);
    const int sx0 = (x0 * dw) / w, sx1 = (x1 * dw) / w;
    for (int j = sx0; j <= sx1 && j < dw; j++)
      hrow[j - sx0] = row[(j * w) / dw];
    gT->pushImage(px + sx0, py + i, sx1 - sx0 + 1, 1, hrow);
  }
  drawFooter("TAP ANYWHERE TO GO BACK");
}

// --- Pages ---------------------------------------------------------------

void drawMain() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  drawHeader("SETTINGS", false);
  // The POWER pill lives in the header's fixed top-right slot — only the
  // MAIN page draws it (hit-tested by headerBtnAt's ">" slot, see handleTap).
  // Danger red like the CLEAR / RESET buttons: it leads to a shutdown.
  tft.fillRoundRect(BTN_NEXT_X, 2, BTN_NEXT_W, BTN_H, 5, colDanger);
  tft.drawRoundRect(BTN_NEXT_X, 2, BTN_NEXT_W, BTN_H, 5, colDangerBd);
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(1);
  tft.setTextColor(C(0xFF, 0xFF, 0xFF));
  tft.drawString("POWER", BTN_NEXT_X + BTN_NEXT_W / 2, 13);
  const char* items[5][2] = {
    { "APPEARANCE",  "theme - units - clock - date" },
    { "LOCATION",    "add / save locations - zone" },
    { "WI-FI",       "networks - join - add" },
    { "STATIONS",    "data source - local NWS station" },
    { "TEMP RANGES", "dog outfit temperatures" },
  };
  for (int i = 0; i < 5; i++)
    drawRow(i, items[i][0], items[i][1], i == sGrid);
  drawFooter("< BACK RETURNS TO THEME PICKER");
}

void drawAppearance() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  drawHeader("APPEARANCE", false);
  char fmt[32];
  snprintf(fmt, sizeof(fmt), "%s",
           userSettings.dateFormat == 0 ? "THURSDAY 12 NOVEMBER 2026"
                                        : "THURSDAY NOVEMBER 12, 2026");
  drawListRow(0, "THEME",       themeName(userSettings.theme), sGrid == 0);
  drawListRow(1, "TEMPERATURE", userSettings.useCelsius ? "CELSIUS" : "FAHRENHEIT", sGrid == 1);
  drawListRow(2, "CLOCK",       userSettings.use24Hour ? "24 HOUR" : "12 HOUR",  sGrid == 2);
  drawListRow(3, "DATE",        fmt, sGrid == 3);
  drawFooter("TAP TO CHANGE");
}

// LOCATION page profile row (Phase 7, one line): a saved profile shows
// "NAME - PLACE" (size 1, trimmed) on the left 75 % — tap to restore —
// plus a red CLEAR box (right 25 %); the active profile (whose stored
// location equals the current one) is the row on the yellow accent
// background (the red CLEAR box is unchanged). An empty slot shows a
// dim EMPTY row — tapping it saves the current location there (like
// SAVE CURRENT).
void drawProfileRow(int i, int y) {
  const LocationProfile* p = profileGet(i);
  if (!p) {
    tft.fillRoundRect(ROW_X, y, ROW_W, PROF_ROW_H, 6, colRowBg);
    tft.drawRoundRect(ROW_X, y, ROW_W, PROF_ROW_H, 6, colRowBd);
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(1);
    tft.setTextColor(colDim);
    tft.drawString("EMPTY", ROW_X + ROW_W / 2, y + PROF_ROW_H / 2 + 1);
    return;
  }
  const bool act = (profileActive() == i);
  char line[96], fit[96];
  snprintf(line, sizeof(line), "%s - %s", p->name,
           p->placeName[0] ? p->placeName : p->postalCode);
  truncText(line, 1, PROF_LEFT_W - 14, fit, sizeof(fit));
  tft.fillRoundRect(ROW_X, y, PROF_LEFT_W, PROF_ROW_H, 6,
                    act ? colBtnBg : (sGrid == 3 + i ? colRowSel : colRowBg));
  tft.drawRoundRect(ROW_X, y, PROF_LEFT_W, PROF_ROW_H, 6,
                    act ? colBtnBd : colRowBd);
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(1);
  tft.setTextColor(act ? colBtnTxt : colText);
  tft.drawString(fit, ROW_X + 8, y + 6);
  // CLEAR (right 25 %) — always a red box, on the active row too.
  tft.fillRoundRect(ROW_X + PROF_LEFT_W, y, ROW_W - PROF_LEFT_W, PROF_ROW_H, 6,
                    colDanger);
  tft.drawRoundRect(ROW_X + PROF_LEFT_W, y, ROW_W - PROF_LEFT_W, PROF_ROW_H,
                    6, colDangerBd);
  tft.setTextDatum(MC_DATUM);
  tft.setTextColor(C(0xFF, 0xFF, 0xFF));
  tft.drawString("CLEAR", ROW_X + PROF_LEFT_W + (ROW_W - PROF_LEFT_W) / 2,
                 y + PROF_ROW_H / 2 + 1);
}

void drawWeather() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  drawHeader("LOCATION", false);
  // The resolved location as plain display text — deliberately without
  // the white button styling (see the WI-FI page's CURRENT NETWORK
  // row). Shows "City, Region, CC" plus the postal code when known;
  // "--" when the location is not resolved yet. The coordinates stay
  // tracked internally (weather data) but are no longer displayed.
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(1);
  tft.setTextColor(colHint);
  tft.drawString("CURRENT LOCATION", ROW_X + 10, LOC_CURR_Y);
  // Phase 7: the active-profile marker (the current location is a saved
  // profile): "* NAME" right-aligned on the label line.
  {
    const LocationProfile* act = profileGet(profileActive());
    if (act) {
      char mk[18];
      snprintf(mk, sizeof(mk), "* %.12s", act->name);
      tft.setTextDatum(TR_DATUM);
      tft.setTextSize(1);
      tft.setTextColor(colBtnBg);
      tft.drawString(mk, 310, LOC_CURR_Y);
      tft.setTextDatum(TL_DATUM);
    }
  }
  char loc[128], locFit[72];   // 128 = worst-case name + " - " + entry
  if (userSettings.placeName[0])
    snprintf(loc, sizeof(loc), "%s%s%s", userSettings.placeName,
             userSettings.postalCode[0] ? " - " : "", userSettings.postalCode);
  else
    snprintf(loc, sizeof(loc), "--");
  int locSz = (txtW(loc, 2) <= 296) ? 2 : 1;
  truncText(loc, locSz, 296, locFit, sizeof(locFit));
  tft.setTextSize(locSz);
  tft.setTextColor(userSettings.placeName[0] ? colBgTxt : colHint);
  tft.drawString(locFit, ROW_X + 10, LOC_VAL_Y);
  // Buttons: ADD LOCATION (postal code / city lookup) and SAVE CURRENT
  // (Phase 7: store the current location + station configuration as a
  // named profile).
  char pc[sizeof(userSettings.postalCode)];
  snprintf(pc, sizeof(pc), "%s",
           userSettings.postalCode[0] ? userSettings.postalCode : "TAP TO ENTER");
  drawListRow(1, "ADD LOCATION", pc, sGrid == 1, false, LOC_ADD_Y, LOC_BTN_H);
  drawListRow(1, "SAVE CURRENT", "CURRENT LOCATION", sGrid == 2, false,
              LOC_SAVE_Y, LOC_BTN_H);
  // Phase 7: the three saved-profile rows.
  for (int i = 0; i < PROFILE_MAX; i++)
    drawProfileRow(i, PROF_ROW_Y0 + i * (PROF_ROW_H + PROF_GAP));
  drawResetButton("CLEAR / RESET");
  // Bottom status line: the pending profile result message (warn
  // colored; red LED while it stays on the page), else the resolved
  // timezone name (the zone follows the location, resolved on every
  // weather fetch — no manual controls).
  {
    char line[48], tz[48];
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(1);
    if (profMsg[0]) {
      tft.setTextColor(profMsgGood ? colBgTxt : colWarn);
      truncText(profMsg, 1, 300, line, sizeof(line));
      tft.drawString(line, 160, LOC_MSG_Y);
    } else {
      tft.setTextColor(colHint);
      snprintf(tz, sizeof(tz), "TIME ZONE: %s", userSettings.timezone.name);
      truncText(tz, 1, 300, line, sizeof(line));
      tft.drawString(line, 160, LOC_MSG_Y);
    }
  }
  char iana[48];
  const char* id = autoTimezoneIana();
  if (id[0])
    snprintf(iana, sizeof(iana), "IANA: %s%s", id,
             autoTimezoneUnsupported() ? " (UNSUPPORTED)" : "");
  else
    snprintf(iana, sizeof(iana), "IANA: - (SET ON FIRST WEATHER UPDATE)");
  drawFooter(iana);
}

// Phase 7 — RESTORE LOCATION page (transient, after tapping a saved
// profile's row): centered status line for each step while the profile is
// applied and the weather is refetched — the same pattern as the ADD
// LOCATION status lines (searching = neutral color, terminal = warn
// unless the outcome is good).
void drawRestore() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  drawHeader("RESTORE LOCATION", false);
  tft.setTextDatum(MC_DATUM);
  int msgSz = (txtW(restoreMsg, 2) <= 300) ? 2 : 1;
  tft.setTextSize(msgSz);
  tft.setTextColor(rstPhase == RST_SEARCHING || rstMsgGood ? colBgTxt : colWarn);
  tft.drawString(restoreMsg, 160, 108);
  drawFooter(rstPhase == RST_SEARCHING ? "" : "TAP < BACK TO GO BACK");
}

// ADD LOCATION search results: one row per candidate place — the display
// name "City, Region, CC" (city, state, country; no coordinates — they are
// not useful for choosing). Paged 5 per page with the same "<"/">" header
// arrows as the TIME ZONE list when the results fill more than one page.
// Tapping a row applies that result (see applyLocation).
void drawPostal() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  drawHeader("ADD LOCATION", geoPage < geoPageCount() - 1, nullptr, geoPage > 0);
  if (postalPhase != PP_RESULTS) {
    // Searching / terminal message: centered status, same pattern as the
    // SCAN page's "Scanning for networks...".
    tft.setTextDatum(MC_DATUM);
    int msgSz = (txtW(postalMsg, 2) <= 300) ? 2 : 1;   // long messages fit size 1
    tft.setTextSize(msgSz);
    // PP_MSG is warn-colored (failure) except when postalMsgGood (a
    // successful Phase 6 station-update outcome).
    tft.setTextColor(postalPhase == PP_SEARCHING || postalMsgGood ? colBgTxt : colWarn);
    tft.drawString(postalMsg, 160, 108);
    drawFooter(postalPhase == PP_SEARCHING ? "" : "TAP < BACK TO GO BACK");
    return;
  }
  for (int i = 0; i < GEO_PER_PAGE; i++) {
    int idx = geoPage * GEO_PER_PAGE + i;
    if (idx >= geoCount) break;
    drawListRow(i, geoResults[idx].place, "", i == sGrid);
  }
  char hint[40];
  if (geoPageCount() > 1)
    snprintf(hint, sizeof(hint), "PAGE %d/%d - TAP TO APPLY", geoPage + 1, geoPageCount());
  else
    snprintf(hint, sizeof(hint), "%d RESULT%s - TAP TO APPLY", geoCount,
             geoCount == 1 ? "" : "S");
  drawFooter(hint);
}

void drawWifi() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  drawHeader("WI-FI (2.4GHz only)", false);
  // Compact rows (see WIFI_ROW_*) leave room for the red reset button at
  // the bottom; the page has no footer, so the status line (transient
  // message first, then the network state) is shown in the row 0 block.
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(1);
  tft.setTextColor(colHint);
  tft.drawString("CURRENT NETWORK", ROW_X + 10, 36);
  char st[64];
  statusText(st, sizeof(st));
  bool on = (WiFi.status() == WL_CONNECTED);
  char cur[48];
  truncText(st, 2, 280, cur, sizeof(cur));
  tft.setTextSize(2);
  tft.setTextColor(wifiMsg[0] || scanning ? colWarn : (on ? colBgTxt : colHint));
  tft.drawString(cur, ROW_X + 10, 48);
  char nval[16];
  if (scanning)            snprintf(nval, sizeof(nval), "SCANNING...");
  else if (netCount > 0)   snprintf(nval, sizeof(nval), "%d FOUND", netCount);
  else                     snprintf(nval, sizeof(nval), "TAP TO SCAN");
  drawListRow(1, "SCAN NETWORKS", nval, sGrid == 1, false, wifiRowY(1), WIFI_ROW_H);
  drawListRow(2, "ADD NETWORK", "TYPE SSID / PASS", sGrid == 2, false, wifiRowY(2), WIFI_ROW_H);
  // Row 3: radio power (off is a session setting, not persisted).
  drawListRow(3, "WIFI ON/OFF", wifiEnabled() ? "ON" : "OFF", sGrid == 3, false, wifiRowY(3), WIFI_ROW_H);
  // Row 4: restore the build-time network (erases user-saved credentials).
  char def[40];
  truncText(WIFI_SSID, 1, 130, def, sizeof(def));
  drawListRow(4, "RESTORE SAVED NETWORK", def, sGrid == 4, false, wifiRowY(4), WIFI_ROW_H);
  drawResetButton("CLEAR / RESET");
}

// Confirmation page behind the red CLEAR / RESET buttons. < BACK (header)
// returns to the settings page without changing anything; only the red
// button performs the reset.
void drawConfirm() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  const char* title =
      (resetTarget == RT_POWER)    ? "POWER OFF" :
      (resetTarget == RT_LOCATION) ? "CLEAR LOCATION" :
      (resetTarget == RT_PROFILE)  ? "CLEAR PROFILE" : "RESET WI-FI";
  drawHeader(title, false);

  const char* lines[5];
  switch (resetTarget) {
    case RT_LOCATION:
      lines[0] = "ERASES: postal code,";
      lines[1] = "latitude, longitude and";
      lines[2] = "place name. The location";
      lines[3] = "becomes UNCONFIGURED.";
      lines[4] = "Timezone is not changed.";
      break;
    case RT_POWER:
      lines[0] = "POWERS THE BOARD OFF:";
      lines[1] = "DISPLAY SLEEPS, BACKLIGHT";
      lines[2] = "AND RADIOS TURN OFF.";
      lines[3] = "TO POWER BACK ON, PRESS";
      lines[4] = "RESET (NEAR THE EDGE)";   // hint line: which button
      break;
    case RT_WIFI:
    default:
      lines[0] = "ERASES THE SAVED WI-FI";
      lines[1] = "CREDENTIALS AND JOINS";
      lines[2] = "THE BUILT-IN DEFAULT";
      lines[3] = "NETWORK.";
      lines[4] = "Radio on/off unchanged.";
      break;
    case RT_PROFILE: {
      const LocationProfile* p = (profClearIdx >= 0) ? profileGet(profClearIdx) : nullptr;
      static char nmLine[24];
      snprintf(nmLine, sizeof(nmLine), "PROFILE: %s", p ? p->name : "?");
      lines[0] = "ERASES THE SAVED";
      lines[1] = nmLine;
      lines[2] = "LOCATION + STATIONS.";
      lines[3] = "THE CURRENT LOCATION";
      lines[4] = "IS NOT CHANGED.";
      break;
    }
  }
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(2);
  for (int i = 0; i < 5; i++) {
    tft.setTextColor(i < 4 ? C(0xFF, 0xFF, 0xFF) : colHint);
    tft.drawString(lines[i], 10, 46 + i * 20);
  }
  drawResetButton(resetTarget == RT_POWER ? "POWER OFF" : "RESET / CLEAR");
  drawFooter("PRESS < BACK TO CANCEL");
}

void drawScan() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  // The top-right corner is the page arrows now (same as the TZ page), so
  // RESCAN is the last row of the list instead of a header pill.
  drawHeader("WI-FI SCAN (2.4GHz only)", scanPage < scanPageCount() - 1, nullptr,
             scanPage > 0);
  if (scanning || netCount == 0) {
    tft.setTextColor(colBgTxt);
    tft.setTextDatum(MC_DATUM);
    tft.setTextSize(2);
    tft.drawString(scanning ? "Scanning for networks..." : "No networks found.", 160, 108);
    // The RESCAN row stays visible even with an empty list, so the page is
    // never a dead end.
    drawListRow(SCAN_PER_PAGE, "RESCAN", "scan again", false);
    drawFooter("");
    return;
  }
  for (int i = 0; i < SCAN_PER_PAGE; i++) {
    int idx = scanPage * SCAN_PER_PAGE + i;
    if (idx >= netCount) break;
    char l[44], val[16];
    snprintf(l, sizeof(l), "%s%s", nets[idx].ssid, nets[idx].secure ? " [WPA]" : "");
    snprintf(val, sizeof(val), "%d dBm", nets[idx].rssi);
    drawListRow(i, l, val, false);
  }
  drawListRow(SCAN_PER_PAGE, "RESCAN", "scan again", false);
  char hint[48];
  if (scanPageCount() > 1)
    snprintf(hint, sizeof(hint), "PAGE %d/%d - TAP A NETWORK TO JOIN",
             scanPage + 1, scanPageCount());
  else
    snprintf(hint, sizeof(hint), "TAP A NETWORK TO JOIN");
  drawFooter(hint);
}

// STATIONS page (Phase 3/4): the data source (Open-Meteo, display-only),
// the preferred NWS station with its details and the firmware-managed
// automatic backup list (Phase 4) - or, when the location has no NWS
// station, a clear message that Open-Meteo is used because no NWS station
// is available - plus the SCAN button that runs the Local Weather Station
// lookup. Only the SCAN button (row slot 2) is tappable; the text around
// it is display-only.
void drawStations() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  drawHeader("STATIONS", false);
  drawFooter("NWS STATIONS (US ONLY) - TAP SCAN TO LOOK UP");

  const int x = ROW_X + 10;
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(1);
  tft.setTextColor(colBgTxt);
  tft.drawString("WEATHER DATA BY OPEN-METEO.COM", x, 40);
  tft.setTextColor(colHint);
  if (userSettings.nwsStationId[0]) {
    tft.drawString("PREFERRED STATION", x, 56);
    char line[52], fit[52];
    snprintf(line, sizeof(line), "%.7s - %.39s",
             userSettings.nwsStationId, userSettings.nwsStationName);
    for (char* c = line; *c; c++) *c = (char)toupper((unsigned char)*c);
    int sz = (txtW(line, 2) <= 296) ? 2 : 1;
    truncText(line, sz, 296, fit, sizeof(fit));
    tft.setTextSize(sz);
    tft.setTextColor(colBgTxt);
    tft.drawString(fit, x, 72);
    char det[40];
    snprintf(det, sizeof(det), "%.1f KM AWAY - %s",
             userSettings.nwsStationDistKm, userSettings.nwsStationProvider);
    tft.setTextSize(1);
    tft.setTextColor(colHint);
    tft.drawString(det, x, 92);
    // Phase 6: the source that actually supplied the last successful
    // dashboard update — a backup id when the preferred's observation was
    // stale or unavailable, Open-Meteo when none was. Shown only after the
    // first successful fetch (wx.valid) so it never shows a guess.
    if (wx.valid) {
      char nowSrc[40];
      if (wx.nwsSourceId[0])
        snprintf(nowSrc, sizeof(nowSrc), "NOW USING: %s%s", wx.nwsSourceId,
                 strcmp(wx.nwsSourceId, userSettings.nwsStationId) != 0
                     ? " (BACKUP)" : "");
      else
        snprintf(nowSrc, sizeof(nowSrc), "NOW USING: OPEN-METEO");
      tft.setTextColor(wx.nwsSourceId[0] ? colBgTxt : colHint);
      tft.drawString(nowSrc, x, 104);   // size 1, above the SCAN row (y=112)
    }
    // Phase 4: automatic backups (firmware-managed, not user-configurable),
    // shown below the SCAN button so the page never grows taller.
    char bk[40] = "BACKUPS:";
    int nb = 0;
    for (int k = 0; k < NWS_BACKUP_MAX; k++) {
      if (!userSettings.nwsStationBackup[k][0]) continue;
      char t[9];
      snprintf(t, sizeof(t), " %s", userSettings.nwsStationBackup[k]);
      strncat(bk, t, sizeof(bk) - strlen(bk) - 1);
      nb++;
    }
    tft.setTextSize(1);
    tft.setTextColor(colHint);
    tft.drawString(nb ? bk : "BACKUPS: NONE", x, 156);
  } else {
    tft.setTextColor(colHint);
    tft.drawString("NO NWS STATION FOR THIS LOCATION", x, 56);
    tft.setTextSize(2);
    tft.setTextColor(colBgTxt);
    tft.drawString("USING OPEN-METEO", x, 72);
  }
  drawListRow(2, "SCAN FOR LOCAL WEATHER STATION", "", sGrid == 2, false,
              112, ROW_H);
}

void draw() {
  // Every long blocking operation in the settings flow (keyboard modal,
  // geocoding, weather fetch, Wi-Fi scan/join) ends in a redraw; re-arm the
  // tap edge so the first tap afterwards is not swallowed. No-op while a
  // finger is still down (a tap that switched the page keeps its suppression).
  settingsTouchRearm();
  switch (page) {
    case PAGE_MAIN:       drawMain();       break;
    case PAGE_APPEARANCE: drawAppearance(); break;
    case PAGE_WEATHER:    drawWeather();    break;
    case PAGE_WIFI:       drawWifi();       break;
    case PAGE_CONFIRM:    drawConfirm();    break;
    case PAGE_SCAN:       drawScan();       break;
    case PAGE_POSTAL:     drawPostal();     break;
    case PAGE_STATIONS:   drawStations();   break;
    case PAGE_STN_SCAN:   drawStnScan();    break;
    case PAGE_RESTORE:    drawRestore();    break;
    case PAGE_TEMP:       if (tempPreview >= 0) drawTempPreview();
                          else                  drawTempRanges();
                          break;
  }
}

// ---------------------------------------------------------------------------
//  NWS observation-station discovery (Phase 3) — the "Local Weather
//  Station" page (PAGE_STN_SCAN), reached from the SCAN button on the
//  STATIONS page.
//
//  Flow (the page stays up through the whole lookup, same pattern as the
//  ADD LOCATION search): tap SCAN -> stnDiscover():
//    wifi check -> points lookup -> station list -> Phase 6.5 quality
//    auto-selection (observation checks of up to 8 nearest suitable with a
//    progress line each, then persist preferred + backups) -> per-page
//    observation checks for display (stnCheckPage) -> results.
//  A row tap selects that station (stnSelect: persist + record the
//  automatic backups from the same scan's quality ranking (Phase 6.5) +
//  back to the STATIONS page); a REFRESH row re-runs the discovery. A definite
//  "no stations" outcome (outside NWS coverage / empty list) shows the
//  message briefly, clears the selection and backups, and returns to the
//  STATIONS page. A temporary failure (network/API) shows a retry message
//  and leaves the saved selection and backups untouched.
// ---------------------------------------------------------------------------

void stnClearSelection();   // defined below stnDiscover, which calls it
void stnSelect(int i);
void postalStatus(const char* m, bool done, bool good);   // defined below

void stnReset() {
  stnPhase = STN_MSG;
  stnMsg[0] = 0;
  stnCount = 0;
  stnPage = 0;
}

int stnPageCount() {
  int p = (stnCount + STN_PER_PAGE - 1) / STN_PER_PAGE;
  return (p < 1) ? 1 : p;
}

// ---------------------------------------------------------------------------
//  Phase 6.5: quality-based selection, shared by the manual SCAN
//  (stnDiscover) and the automatic post-location-change update
//  (autoDiscoverStations): same check set, same ranking, same persistence.
// ---------------------------------------------------------------------------

// Observation check set: the NWS_RANK_CHECK_MAX nearest suitable stations
// within NWS_RANK_RADIUS_MAX_KM (stn[] is nearest-first after
// nwsRankPrepare; that is equivalent to growing a 10 km radius in 10 km
// steps up to 100 km). Writes station indices into idx.
int stnRankCheckSet(int* idx, int maxIdx) {
  int n = 0;
  for (int i = 0; i < stnCount && n < maxIdx; i++) {
    if (!nwsStationSuitable(&stn[i])) continue;
    if (stn[i].distKm > NWS_RANK_RADIUS_MAX_KM) break;   // nearest first
    idx[n++] = i;
  }
  return n;
}

// Persist preferred + automatic backups (Phase 4 shape, Phase 6.5 content)
// to NVS and log one line.
void stnPersistSelection(const NwsStation* pref, const NwsStation* backups,
                         int nBk, const char* how) {
  snprintf(userSettings.nwsStationId, sizeof(userSettings.nwsStationId),
           "%s", pref->id);
  snprintf(userSettings.nwsStationName, sizeof(userSettings.nwsStationName),
           "%s", pref->name);
  userSettings.nwsStationDistKm = pref->distKm;
  snprintf(userSettings.nwsStationProvider, sizeof(userSettings.nwsStationProvider),
           "%s", pref->provider);
  for (int k = 0; k < NWS_BACKUP_MAX; k++)
    snprintf(userSettings.nwsStationBackup[k],
             sizeof(userSettings.nwsStationBackup[k]),
             "%s", k < nBk ? backups[k].id : "");
  saveNwsStation();
  char bkl[36] = "";
  for (int k = 0; k < nBk; k++) {
    char t[9];
    snprintf(t, sizeof(t), " %s", backups[k].id);
    strncat(bkl, t, sizeof(bkl) - strlen(bkl) - 1);
  }
  Serial.printf("[STN] %s: %s (%s) %.1f km backups:%s\n", how, pref->id,
                pref->name, (double)pref->distKm, bkl);
  // Phase 7: keep the active saved profile's station configuration in sync
  // (in place) so a later RESTORE returns to what the user last used.
  profileSyncStations();
}

// Check the observations of the check set (one progress line per station
// so the page never looks frozen) and persist the quality-ranked preferred
// + up to NWS_BACKUP_MAX backups. prog picks the progress-line style
// (this page's stnMsg vs the ADD LOCATION centered status line).
// Returns 0 when a selection was persisted, -1 when no suitable station
// exists at all (the selection is left untouched; the caller shows its
// own message).
enum StnProg { STNPROG_SCAN, STNPROG_POSTAL };
int stnAutoSelect(StnProg prog) {
  int idx[NWS_RANK_CHECK_MAX];
  const int nCheck = stnRankCheckSet(idx, NWS_RANK_CHECK_MAX);
  if (nCheck == 0) {
    // Sparse area: no suitable station within NWS_RANK_RADIUS_MAX_KM.
    // Keep the Phase 6 behavior: nearest suitable overall (any distance),
    // backups by the 100 km rule (none qualify there).
    int pick = -1;
    for (int i = 0; i < stnCount; i++)
      if (nwsStationSuitable(&stn[i])) { pick = i; break; }
    if (pick < 0) return -1;
    NwsStation tmp[NWS_BACKUP_MAX];
    const int nBk = nwsBuildFallbackList(stn, stnCount, stn[pick].id, tmp,
                                         NWS_BACKUP_MAX);
    stnPersistSelection(&stn[pick], tmp, nBk, "auto (nearest beyond 100 km)");
    return 0;
  }
  if (ntpIsSynced()) {
    for (int k = 0; k < nCheck; k++) {
      if (prog == STNPROG_SCAN) {
        snprintf(stnMsg, sizeof(stnMsg), "CHECKING %s ...", stn[idx[k]].id);
        stnPhase = STN_SEARCHING;
        draw();
        delay(50);
      } else {
        char m[24];
        snprintf(m, sizeof(m), "CHECKING %s ...", stn[idx[k]].id);
        postalStatus(m, false, false);
      }
      nwsFetchLatestObs(&stn[idx[k]]);
    }
  }
  // Candidates = the check set (nearest first). Without NTP the ranking
  // is plain nearest order and no observation was fetched (no reliable
  // freshness comparison is possible).
  NwsStation cand[NWS_RANK_CHECK_MAX];
  for (int k = 0; k < nCheck; k++) cand[k] = stn[idx[k]];
  NwsStation sel[NWS_BACKUP_MAX + 1];
  const int nSel = nwsRankStations(cand, nCheck, ntpIsSynced(), nullptr,
                                   sel, NWS_BACKUP_MAX + 1);
  stnPersistSelection(&sel[0], sel + 1, nSel - 1, "auto (quality-ranked)");
  return 0;
}

// Fetch the latest observation for the current page's stations that
// haven't been checked yet (up to STN_PER_PAGE requests), then show the
// results. Runs on entry to the page and on every page turn.
void stnCheckPage() {
  ledActivityBegin();   // observation-quality checks are network calls
  stnPhase = STN_SEARCHING;
  const int first = stnPage * STN_PER_PAGE;
  const int last  = (first + STN_PER_PAGE < stnCount) ? first + STN_PER_PAGE : stnCount;
  for (int i = first; i < last; i++) {
    if (stn[i].hasObs || stn[i].obsFail) continue;
    snprintf(stnMsg, sizeof(stnMsg), "CHECKING %s ...", stn[i].id);
    draw();
    delay(50);
    nwsFetchLatestObs(&stn[i]);   // on failure sets obsFail; the row shows it
  }
  stnPhase = STN_RESULTS;
  draw();
  ledActivityEnd();
}

void stnDiscoverRun() {   // renamed: wrapped by stnDiscover() below
  stnReset();
  stnPhase = STN_SEARCHING;
  if (!wifiEnabled()) {
    stnPhase = STN_MSG;
    snprintf(stnMsg, sizeof(stnMsg), "TURN WIFI ON");
    draw();
    return;
  }
  snprintf(stnMsg, sizeof(stnMsg), "CONNECTING TO WIFI...");
  draw();
  delay(50);
  if (!wifiEnsureConnected()) {
    stnPhase = STN_MSG;
    snprintf(stnMsg, sizeof(stnMsg), "WIFI NOT CONNECTED");
    draw();
    return;
  }
  snprintf(stnMsg, sizeof(stnMsg), "LOOKING UP NWS POINT...");
  draw();
  delay(50);
  char stationsUrl[64];
  const int r = nwsPointsLookup(userSettings.lat, userSettings.lon, stationsUrl,
                                sizeof(stationsUrl));
  if (r == -2) {                        // 404: outside NWS coverage
    userSettings.nwsCovered = false;    // persist via stnClearSelection()
    stnPhase = STN_MSG;
    snprintf(stnMsg, sizeof(stnMsg), "NOT IN NWS COVERAGE");
    draw();
    delay(2000);                        // show it, then back to STATIONS page
    stnClearSelection();
    return;
  }
  if (r != 0) {
    stnPhase = STN_MSG;
    snprintf(stnMsg, sizeof(stnMsg), "NWS LOOKUP FAILED - RETRY");
    draw();
    return;
  }
  userSettings.nwsCovered = true;       // the LED red condition follows this
  saveNwsStation();
  snprintf(stnMsg, sizeof(stnMsg), "FETCHING STATION LIST...");
  draw();
  delay(50);
  // The station list (and with it the observations) may have changed, so
  // drop all cached per-station observation state before parsing.
  for (int i = 0; i < STN_MAX; i++) {
    stn[i].hasObs = false;
    stn[i].obsFail = false;
  }
  stnCount = nwsFetchStations(stationsUrl, stn, STN_MAX);
  if (stnCount < 0) {
    stnPhase = STN_MSG;
    stnCount = 0;
    snprintf(stnMsg, sizeof(stnMsg), "STATION LIST FAILED - RETRY");
    draw();
    return;
  }
  if (stnCount == 0) {
    stnPhase = STN_MSG;
    snprintf(stnMsg, sizeof(stnMsg), "NO STATIONS FOUND");
    draw();
    delay(2000);                        // show it, then back to STATIONS page
    stnClearSelection();
    return;
  }
  // Phase 6.5: distances from the user's coordinates (nearest-first),
  // then the quality auto-selection - observation checks of up to 8
  // nearest suitable stations with a progress line each, persisting the
  // preferred + automatic backups. The results below remain tappable to
  // override the pick.
  nwsRankPrepare(stn, stnCount, userSettings.lat, userSettings.lon);
  if (stnAutoSelect(STNPROG_SCAN) < 0)
    Serial.println("[STN] scan: no suitable station, selection untouched");
  stnPage = 0;
  stnCheckPage();                       // -> results (nested activity)
}

// Manual STATION SCAN: one busy activity over the whole discovery (points
// lookup, station list, observation-quality checks).
void stnDiscover() {
  ledActivityBegin();
  stnDiscoverRun();
  ledActivityEnd();
}

// The scan definitively found no stations for the current location
// (outside NWS coverage or empty list): clear the persisted selection AND
// its automatic backups (Phase 4) so the STATIONS page shows the
// Open-Meteo-only messaging, and return there. (Temporary network/API
// failures never reach here - they keep the saved selection intact.)
void stnClearSelection() {
  userSettings.nwsStationId[0] = 0;
  userSettings.nwsStationName[0] = 0;
  userSettings.nwsStationDistKm = 0.0f;
  userSettings.nwsStationProvider[0] = 0;
  for (int k = 0; k < NWS_BACKUP_MAX; k++)
    userSettings.nwsStationBackup[k][0] = 0;
  saveNwsStation();
  // Phase 7: mirror the cleared station configuration into the active
  // saved profile (a no-op when there is no active association).
  profileSyncStations();
  page = PAGE_STATIONS;
  sGrid = 2;
  draw();
}

// Row tap on the Local Weather Station page: select that station (persisted
// to NVS), record the automatic backups (Phase 6.5), and return to the
// STATIONS page with the local station populated.
void stnSelect(int i) {
  if (i < 0 || i >= stnCount) return;
  const NwsStation* s = &stn[i];
  // Phase 6.5: automatic backups = the same quality ranking over the
  // scan's check set (suitable, within NWS_RANK_RADIUS_MAX_KM, observations
  // where checked), excluding the pick itself. Without NTP that is plain
  // nearest order - exactly the Phase 4 nwsBuildFallbackList result.
  int idx[NWS_RANK_CHECK_MAX];
  const int nCheck = stnRankCheckSet(idx, NWS_RANK_CHECK_MAX);
  NwsStation cand[NWS_RANK_CHECK_MAX];
  for (int k = 0; k < nCheck; k++) cand[k] = stn[idx[k]];
  NwsStation tmp[NWS_BACKUP_MAX];
  const int nBk = nwsRankStations(cand, nCheck, ntpIsSynced(), s->id, tmp,
                                  NWS_BACKUP_MAX);
  stnPersistSelection(s, tmp, nBk, "selected");
  page = PAGE_STATIONS;
  sGrid = 2;
  draw();
}

// One station row, two lines:
//   "KNYC - NEW YORK CITY, CENTRAL PARK     8.7 KM"
//   "60.1 F CLEAR - 5M AGO"    (warn colour when the observation is stale)
void drawStationRow(int i, const NwsStation* s) {
  int y = ROW_Y0 + i * (ROW_H + ROW_GAP);
  tft.fillRoundRect(ROW_X, y, ROW_W, ROW_H, 6, colRowBg);
  tft.drawRoundRect(ROW_X, y, ROW_W, ROW_H, 6, colRowBd);
  tft.setTextDatum(TL_DATUM);

  char label[50];
  snprintf(label, sizeof(label), "%.4s - %.39s", s->id, s->name);
  for (char* c = label; *c; c++) *c = (char)toupper((unsigned char)*c);

  char dist[12];
  if (s->distKm < 100.0f)
    snprintf(dist, sizeof(dist), "%.1f KM", s->distKm);
  else
    snprintf(dist, sizeof(dist), "%d KM", (int)(s->distKm + 0.5f));

  // Line 1: label (trimmed to fit) + right-aligned distance.
  const int lx = ROW_X + 10;
  const int budget = (ROW_X + ROW_W - 10) - lx - txtW(dist, 1) - 8;
  if (txtW(label, 2) <= 180) {
    tft.setTextSize(2);
    tft.setTextColor(colText);
    tft.drawString(label, lx, y + 7);
  } else {
    char t[50];
    snprintf(t, sizeof(t), "%s", label);
    size_t n = strlen(t);
    while (n > 3 && txtW(t, 1) > budget) { t[n - 1] = 0; n--; }
    tft.setTextSize(1);
    tft.setTextColor(colText);
    tft.drawString(t, lx, y + 13);
  }
  tft.setTextDatum(TR_DATUM);   // right-align the distance at the row edge
  tft.setTextSize(1);
  tft.setTextColor(colDim);
  tft.drawString(dist, 308, y + 12);

  // Line 2: latest observation + age (warn when stale).
  char obs[60];
  uint16_t obsCol = colDim;
  if (s->hasObs) {
    char age[16];
    nwsAgeText(s->obsAgeSec, age, sizeof(age));
    // No \xB0 degree sign: the GLCD bitmap font has no such glyph (draws a
    // checkered box); the main screen likewise omits it ("57.0 F").
    if (isnan(s->obsTempC))
      snprintf(obs, sizeof(obs), "%s - %s", s->obsText[0] ? s->obsText : "NO DATA", age);
    else if (userSettings.useCelsius)
      snprintf(obs, sizeof(obs), "%.1f C %s - %s", s->obsTempC, s->obsText, age);
    else
      snprintf(obs, sizeof(obs), "%.1f F %s - %s",
               s->obsTempC * 9.0f / 5.0f + 32.0f, s->obsText, age);
    if (s->obsAgeSec >= NWS_OBS_FRESH_MAX_S) obsCol = colWarn;
  } else if (s->obsFail) {
    snprintf(obs, sizeof(obs), "OBSERVATION FETCH FAILED");
  } else {
    snprintf(obs, sizeof(obs), "OBSERVATION NOT CHECKED");
  }
  tft.setTextDatum(TL_DATUM);
  tft.setTextSize(1);
  tft.setTextColor(obsCol);
  tft.drawString(obs, lx, y + ROW_H - 8);
}

void drawStnScan() {
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  if (stnPhase != STN_RESULTS) {
    drawHeader("LOCAL WEATHER STATION", false);
    tft.setTextDatum(MC_DATUM);
    const int msgSz = (txtW(stnMsg, 2) <= 300) ? 2 : 1;
    tft.setTextSize(msgSz);
    tft.setTextColor(stnPhase == STN_SEARCHING ? colBgTxt : colWarn);
    tft.drawString(stnMsg, 160, 108);
    drawListRow(STN_PER_PAGE, "REFRESH", "look up again", sGrid == STN_PER_PAGE);
    drawFooter(stnPhase == STN_SEARCHING ? "PLEASE WAIT" : "TAP REFRESH TO RETRY");
    return;
  }
  drawHeader("LOCAL WEATHER STATION", stnPage < stnPageCount() - 1, nullptr,
             stnPage > 0);
  const int first = stnPage * STN_PER_PAGE;
  for (int i = 0; i < STN_PER_PAGE; i++) {
    const int idx = first + i;
    if (idx >= stnCount) break;
    drawStationRow(i, &stn[idx]);
  }
  drawListRow(STN_PER_PAGE, "REFRESH", "look up again", sGrid == STN_PER_PAGE);
  char hint[48];
  if (stnPageCount() > 1)
    snprintf(hint, sizeof(hint), "PAGE %d/%d - TAP A STATION TO SELECT",
             stnPage + 1, stnPageCount());
  else
    snprintf(hint, sizeof(hint), "%d STATION(S) - TAP A STATION TO SELECT",
             stnCount);
  drawFooter(hint);
}

// --- Actions -------------------------------------------------------------

// Return to the THEME picker (entry point); its "< BACK" goes to the
// dashboard and repaints it.
void backToPicker() {
  sActive = false;
  refreshDogImage();   // the dog buffer may be stale: a TEMP RANGES change
                       // (or the outfit preview) can make it no longer match
                       // the current weather + band limits. A no-op (strcmp)
                       // when the selection hasn't changed.
  themeSelectScreen = true;
  previewTheme = userSettings.theme;   // preview follows the saved theme
  pickerEnter();   // the press that tapped "< BACK" is still down; let the
                   // picker swallow it instead of acting on the new screen
  drawThemePicker();
}

void scanNetworks() {
  // One activity over scan + reconnect: the LED stays blue the whole time
  // and only settles (green/red) after the connection state is known.
  ledActivityBegin();
  ledAdvisoryOff();   // a new scan replaces any previous failure warning
  scanPage = 0;
  scanning = true;
  setStatus("");
  draw();
  delay(50);
  netCount = wifiScanNetworks(nets, SCAN_LIST_MAX, WIFI_MIN_RSSI);
  scanning = false;
  draw();   // show the results while the link comes back
  // The scan needed the link down for a reliable result, and the main
  // loop's 10 s reconnect is paused while Settings is open — so the scan
  // flow restores the connection itself, with a visible status (otherwise
  // the user sees OFFLINE for the rest of the session).
  WifiCreds c = wifiCredentials();
  setStatus("RECONNECTING...");
  draw();
  delay(50);
  bool up = wifiConnectTo(c.ssid, c.pass);
  setStatus(up ? "CONNECTED" : "OFFLINE");
  draw();
  ledActivityEnd();
}

// Join nets[i]; password via the QWERTY keyboard when the network is
// secured. ENTER commits, < BACK discards (the previously saved password,
// if any, stays in NVS). On success the new credentials are saved to NVS.
void joinNet(int i) {
  if (i < 0 || i >= netCount) return;
  char ssid[WIFI_SSID_MAX + 2] = "";                  // nets[] ssid is [33]: keep it whole
  snprintf(ssid, sizeof(ssid), "%s", nets[i].ssid);   // stable copy: a RESCAN could rewrite nets[]
  char pass[65] = "";
  if (nets[i].secure) {
    int r = keyboardQwerty(ssid, "WIFI PASSWORD", pass, sizeof(pass));
    if (r != KEY_OK) { draw(); return; }        // < BACK: previous password kept
    // An empty password is allowed: some WPA networks genuinely use none.
    // (Open networks never reach the keyboard at all.)
  }
  setStatus("JOINING...");
  draw();
  delay(50);
  ledActivityBegin();   // the join attempt (keyboard entry above stays green/red)
  if (wifiConnectTo(nets[i].ssid, pass)) {
    wifiSaveCredentials(nets[i].ssid, pass);
    snprintf(savedSsid, sizeof(savedSsid), "%.31s", nets[i].ssid);
    setStatus("CONNECTED");
    page = PAGE_WIFI;
    sGrid = 1;      // highlight the SCAN NETWORKS row (row 0 is status only)
    draw();
    ledAdvisoryOff();
  } else {
    setStatus("FAILED");
    draw();
    ledAdvisoryOn();   // keep red while the failure line is on screen
  }
  ledActivityEnd();
}

// Manual entry (ADD NETWORK row): type an SSID, then a password. ENTER
// with an empty password field joins with none, like an open network. On
// success the credentials are saved to NVS — exactly like joinNet().
void addNet() {
  char ssid[WIFI_SSID_MAX + 1] = "";
  if (keyboardQwerty("ADD NETWORK", "SSID (UP TO 31 CHARS)", ssid,
                     sizeof(ssid)) != KEY_OK) {
    draw();
    return;
  }
  if (ssid[0] == 0) { draw(); return; }   // an empty SSID has nothing to join
  char pass[65] = "";
  if (keyboardQwerty(ssid, "WIFI PASSWORD (ENTER = BLANK)", pass,
                     sizeof(pass)) != KEY_OK) {
    draw();
    return;
  }
  setStatus("JOINING...");
  draw();
  delay(50);
  ledActivityBegin();   // the join attempt (keyboard entry above stays green/red)
  if (wifiConnectTo(ssid, pass)) {
    wifiSaveCredentials(ssid, pass);
    snprintf(savedSsid, sizeof(savedSsid), "%.31s", ssid);
    setStatus("CONNECTED");
    sGrid = 1;
    draw();
    ledAdvisoryOff();
  } else {
    setStatus("FAILED");
    draw();
    ledAdvisoryOn();   // keep red while the failure line is on screen
  }
  ledActivityEnd();
}

// WIFI ON/OFF row: off kills the radio (the main loop's auto-reconnect is
// paused while it is off); on reconnects with the current credentials.
void toggleRadio() {
  if (wifiEnabled()) {
    wifiSetRadio(false);
    setStatus("");
    draw();
  } else {
    WifiCreds c = wifiCredentials();
    setStatus("JOINING...");
    draw();
    delay(50);
    ledActivityBegin();
    const bool up = wifiConnectTo(c.ssid, c.pass);
    setStatus(up ? "CONNECTED" : "FAILED");
    draw();
    ledActivityEnd();
    if (up) ledAdvisoryOff();
    else    ledAdvisoryOn();   // keep red while the failure line is on screen
  }
}

// RESTORE SAVED NETWORK row: erase user-saved credentials from NVS and connect to
// the build-time network (local_config.h). A wrong tap costs at most one
// re-join: the build-time network is exactly what the device boots with.
void restoreDefault() {
  wifiForgetCredentials();
  snprintf(savedSsid, sizeof(savedSsid), "%.31s", WIFI_SSID);
  setStatus("JOINING...");
  draw();
  delay(50);
  setStatus(wifiConnectTo(WIFI_SSID, WIFI_PASS) ? "CONNECTED" : "FAILED");
  sGrid = 4;
  draw();
}

// WI-FI reset (confirmation page): erase the user-saved credentials from
// NVS and return to the built-in defaults (local_config.h). The radio
// on/off state is preserved: while ON it reconnects to the built-in network
// now; while OFF the defaults simply take over on the next manual "on".
void doWifiReset() {
  wifiForgetCredentials();
  if (wifiEnabled()) {
    setStatus("JOINING...");
    draw();
    delay(50);
    ledActivityBegin();
    const bool up = wifiConnectTo(WIFI_SSID, WIFI_PASS);
    setStatus(up ? "CONNECTED" : "FAILED");
    draw();
    ledActivityEnd();
    if (up) ledAdvisoryOff();
    else    ledAdvisoryOn();   // keep red while the failure line is on screen
  }
  page = PAGE_WIFI;
  sGrid = 1;
  draw();
}

// A US ZIP+4 is "#####-####"; the lookup query uses the base 5 digits
// (Open-Meteo's index is keyed on 5-digit ZIPs), but the full code the
// user typed is what gets stored and displayed.
static bool isZipPlus4(const char* c) {
  for (int i = 0; i < 4; i++) if (!isdigit((unsigned char)c[i])) return false;
  if (c[4] != '-') return false;
  for (int i = 5; i < 9; i++) if (!isdigit((unsigned char)c[i])) return false;
  return c[9] == 0;
}

// ADD LOCATION row: QWERTY entry — a postal code (US ZIP, ZIP+4, or
// international code) or a city name ("NEW YORK, NY", "WELLINGTON, NZ").
// Letters and the "," symbol come from the 123 page of the same keyboard.
// The entered text is saved on entry; coordinates and the place name are
// applied only when the user taps a result (0 results / network failure
// -> the entry is kept, a status line is shown, and the coordinates stay
// put).
void editLocation() {
  char code[sizeof(userSettings.postalCode)];
  snprintf(code, sizeof(code), "%s", userSettings.postalCode);
  if (keyboardQwerty("ADD LOCATION", "POSTAL CODE OR CITY", code,
                     sizeof(code)) != KEY_OK) {
    draw();
    return;
  }
  // Sanitize: uppercase (postal codes and city names are both
  // case-insensitive for these lookups) + trim.
  for (char* p = code; *p; p++)
    if (*p >= 'a' && *p <= 'z') *p += (int)('A' - 'a');
  char* s = code;
  while (*s == ' ') s++;
  memmove(code, s, strlen(s) + 1);
  size_t n = strlen(code);
  while (n > 0 && code[n - 1] == ' ') code[--n] = 0;
  if (code[0] == 0) { draw(); return; }   // empty entry: discard

  // Store the text the user actually entered (ZIP+4 stays ZIP+4); the
  // lookup query is the base 5 digits for a ZIP+4, everything else
  // (codes and city names) goes through unchanged.
  snprintf(userSettings.postalCode, sizeof(userSettings.postalCode), "%s", code);
  saveLocation();

  char query[sizeof(code)];
  if (isZipPlus4(code)) snprintf(query, sizeof(query), "%.5s", code);
  else                  snprintf(query, sizeof(query), "%s", code);

  // The ADD LOCATION page stays up through the whole lookup: searching
  // status first, then the results (or a terminal message) on the same
  // screen. The header's "< BACK" is the escape hatch at any point.
  ledAdvisoryOff();   // a new lookup replaces any previous failure message
  setStatus("");
  page = PAGE_POSTAL;
  sGrid = 0;
  geoPage = 0;
  postalMsgGood = false;
  postalPhase = PP_SEARCHING;
  snprintf(postalMsg, sizeof(postalMsg), "LOOKING UP ON OPEN-METEO...");
  draw();
  delay(50);
  // One activity over both lookups (Open-Meteo + Nominatim fallback): no
  // green flash between the services or before the result message.
  ledActivityBegin();
  int nRes = geocodePostalOpenMeteo(query, geoResults, GEO_LIST_MAX);
  if (nRes == 0) {
    // Definite no-match — usually an international code or a city+state
    // phrase Open-Meteo's name index doesn't cover; Nominatim gets one
    // look. A network failure (-1) is not retried against a second service.
    snprintf(postalMsg, sizeof(postalMsg), "FALLING BACK TO NOMINATIM...");
    draw();
    delay(50);
    nRes = geocodePostalNominatim(query, geoResults, GEO_LIST_MAX);
  }
  if (nRes > 0) {
    geoCount = nRes;
    postalPhase = PP_RESULTS;
    ledAdvisoryOff();
  } else if (nRes < 0) {
    postalPhase = PP_MSG;
    snprintf(postalMsg, sizeof(postalMsg), "LOOKUP FAILED - RETRY");
    ledAdvisoryOn();   // keep red while the message stays on the page
  } else {
    postalPhase = PP_MSG;
    snprintf(postalMsg, sizeof(postalMsg), "NO MATCH FOR %.23s", code);
    ledAdvisoryOn();   // keep red while the message stays on the page
  }
  ledActivityEnd();
  draw();
}

// ---------------------------------------------------------------------------
//  Phase 6: automatic NWS station update after a confirmed location
//  change. Runs on the ADD LOCATION page (PAGE_POSTAL) after
//  applyLocation() has saved the new coordinates and before returning to
//  the LOCATION page — the centered status lines use the same pattern as
//  the Open-Meteo location lookup above.
//
//  1. The previous station selection (preferred + automatic backups) is
//     invalidated first: it belongs to the old location and must not be
//     reused for the new one.
//  2. Discovery runs: the NWS points lookup, the station list, then the
//     Phase 6.5 quality selection: the observations of up to 8 nearest
//     suitable stations are checked (one status line each) and the
//     preferred + automatic backups are the quality-ranked result (distance
//     + freshness; nwsRankStations) — exactly what a SCAN auto-selection
//     would persist. The user can still change the pick afterwards
//     (STATIONS page -> SCAN -> tap a row).
//  3. The outcome is shown briefly, then applyLocation() returns to the
//     LOCATION page:
//       stations found       "NWS: KLGA + 3 BACKUPS" (neutral color)
//       outside coverage /
//       empty list           "NO NWS STATIONS - USING OPEN-METEO"
//       no suitable station  "NO SUITABLE STATION - OPEN-METEO"
//       transient failure    "STATION UPDATE FAILED - RETRY" — the SCAN
//       (network / API)       button on the STATIONS page re-runs the
//                             discovery; a failure never touches the
//                             coordinates or any unrelated setting.
// ---------------------------------------------------------------------------

// Centered ADD LOCATION status line: progress (PP_SEARCHING) or the final
// outcome (PP_MSG, shown for 2 s so it is readable before the page leaves).
void postalStatus(const char* m, bool done, bool good) {
  postalPhase = done ? PP_MSG : PP_SEARCHING;
  postalMsgGood = good;
  snprintf(postalMsg, sizeof(postalMsg), "%s", m);
  draw();
  delay(done ? 2000 : 50);
}

void autoDiscoverStations() {
  // 1) Invalidate the previous selection (it belongs to the old location).
  userSettings.nwsStationId[0] = 0;
  userSettings.nwsStationName[0] = 0;
  userSettings.nwsStationDistKm = 0.0f;
  userSettings.nwsStationProvider[0] = 0;
  for (int k = 0; k < NWS_BACKUP_MAX; k++)
    userSettings.nwsStationBackup[k][0] = 0;
  saveNwsStation();
  Serial.println("[STN] location changed: previous station selection cleared");

  postalStatus("UPDATING NWS STATIONS...", false, false);
  if (!wifiEnabled()) { postalStatus("TURN WIFI ON", true, false); return; }
  postalStatus("CONNECTING TO WIFI...", false, false);
  if (!wifiEnsureConnected()) {
    postalStatus("WIFI NOT CONNECTED", true, false);
    return;
  }
  postalStatus("LOOKING UP NWS POINT...", false, false);
  char stationsUrl[64];
  const int r = nwsPointsLookup(userSettings.lat, userSettings.lon,
                                stationsUrl, sizeof(stationsUrl));
  if (r == -2) {   // 404: outside NWS coverage
    userSettings.nwsCovered = false;    // healthy for non-US sites: no red LED
    saveNwsStation();
    postalStatus("NO NWS STATIONS - USING OPEN-METEO", true, false);
    return;
  }
  if (r != 0) { postalStatus("STATION UPDATE FAILED - RETRY", true, false); return; }
  userSettings.nwsCovered = true;
  saveNwsStation();
  postalStatus("FETCHING STATION LIST...", false, false);
  // The station list (and with it the cached observation state) may have
  // changed: drop it before parsing, same as stnDiscover().
  for (int i = 0; i < STN_MAX; i++) {
    stn[i].hasObs = false;
    stn[i].obsFail = false;
  }
  stnCount = nwsFetchStations(stationsUrl, stn, STN_MAX);
  if (stnCount < 0)  { postalStatus("STATION UPDATE FAILED - RETRY", true, false); return; }
  if (stnCount == 0) { postalStatus("NO NWS STATIONS - USING OPEN-METEO", true, false); return; }

  // 2) Phase 6.5 quality selection: check the observations of up to
  // NWS_RANK_CHECK_MAX nearest suitable stations (one progress line each,
  // the page stays alive) and persist the quality-ranked preferred +
  // automatic backups. Sparse areas (nothing suitable within
  // NWS_RANK_RADIUS_MAX_KM) keep the Phase 6 fallback: nearest suitable
  // overall (any distance).
  nwsRankPrepare(stn, stnCount, userSettings.lat, userSettings.lon);
  if (stnAutoSelect(STNPROG_POSTAL) < 0) {
    postalStatus("NO SUITABLE STATION - OPEN-METEO", true, false);
    return;
  }

  // 3) Brief result, then applyLocation() returns to the LOCATION page.
  int nBk = 0;
  for (int k = 0; k < NWS_BACKUP_MAX; k++)
    if (userSettings.nwsStationBackup[k][0]) nBk++;
  char m[40];
  if (nBk > 0) snprintf(m, sizeof(m), "NWS: %s + %d BACKUPS",
                        userSettings.nwsStationId, nBk);
  else         snprintf(m, sizeof(m), "NWS: %s", userSettings.nwsStationId);
  postalStatus(m, true, true);
}

// Tap on a location search result: apply the coordinates (mode ->
// MANUAL), keep the entered code/city, store the resolved place name,
// update the NWS station list for the new location (Phase 6), and refetch
// the weather for the new location.
void applyLocation(int i) {
  if (i < 0 || i >= geoCount) return;
  // One activity over the whole apply (station update + weather refetch):
  // the status lines in between never flash the LED green.
  ledActivityBegin();
  const GeoResult& g = geoResults[i];
  userSettings.lat = g.lat;
  userSettings.lon = g.lon;
  userSettings.locationMode = SettingMode::MANUAL;
  // g.place is the full display string; fall back to the primary name so
  // a result can never be applied with an empty CURRENT LOCATION.
  snprintf(userSettings.placeName, sizeof(userSettings.placeName), "%s",
           g.place[0] ? g.place : g.name);
  saveLocation();
  // Phase 7: a location change makes the saved-profile association stale —
  // the new location is not one of the saved profiles (the profiles
  // themselves are kept).
  profileClearActive();
  Serial.printf("[GEO] applied: place=\"%s\" entry=\"%s\"\n",
                userSettings.placeName, userSettings.postalCode);
  // Phase 6: station update BEFORE returning to the LOCATION page — it
  // stays on this page with the centered status lines, then applyLocation
  // continues with the weather refetch (which uses the new station chain).
  autoDiscoverStations();
  fetchWeather();   // nested activity
  page = PAGE_WEATHER;
  sGrid = 0;
  draw();
  ledActivityEnd();
}

// Phase 7 — SAVE CURRENT (LOCATION page): QWERTY entry of a profile
// name (up to 12 chars, enforced by the keyboard's buffer limit). The
// current location + station configuration is stored in the first empty
// slot and becomes the active profile. The outcome is shown on the page's
// result line (name required / duplicate / capacity / save failure).
void saveCurrentProfile() {
  profMsg[0] = 0;
  ledAdvisoryOff();   // a new save attempt replaces the previous result line
  if (profileCount() >= PROFILE_MAX) {
    // All slots in use: do not open the keyboard — there is nowhere to
    // save. The LOCATION page shows the result on its bottom status line.
    snprintf(profMsg, sizeof(profMsg), "NO FREE SLOTS - CLEAR A SAVED LOCATION");
    draw();
    ledAdvisoryOn();   // keep red while the warning stays on the page
    return;
  }
  if (userSettings.locationMode == SettingMode::UNCONFIGURED) {
    snprintf(profMsg, sizeof(profMsg), "SET A LOCATION FIRST");
    draw();
    return;
  }
  char name[PROFILE_NAME_MAX + 1] = { 0 };
  if (keyboardQwerty("SAVE CURRENT", "PROFILE NAME (UP TO 12 CHARS)", name,
                     sizeof(name)) != KEY_OK) {
    draw();               // < BACK: discarded
    return;
  }
  // Trim surrounding spaces (the keyboard can insert them); keep the
  // case as typed.
  char* s = name;
  while (*s == ' ') s++;
  memmove(name, s, strlen(s) + 1);
  size_t n = strlen(name);
  while (n > 0 && name[n - 1] == ' ') name[--n] = 0;
  if (n == 0) {
    snprintf(profMsg, sizeof(profMsg), "NAME REQUIRED");
  } else if (profileNameTaken(name)) {
    snprintf(profMsg, sizeof(profMsg), "NAME IS ALREADY IN USE");
  } else {
    ledActivityBegin();   // the profile save itself (keyboard entry stays idle)
    const int r = profileSaveCurrent(name);
    ledActivityEnd();
    if (r == 0) {
      snprintf(profMsg, sizeof(profMsg), "SAVED: %s", name);
      profMsgGood = true;
    } else if (r == -2) {
      // Unreachable (capacity is pre-checked above); keep in sync.
      snprintf(profMsg, sizeof(profMsg), "NO FREE SLOTS - CLEAR A SAVED LOCATION");
      ledAdvisoryOn();   // keep red while the warning stays on the page
    } else {
      snprintf(profMsg, sizeof(profMsg), "SAVE FAILED - RETRY");
      ledAdvisoryOn();   // keep red while the warning stays on the page
    }
  }
  draw();
}

// Centered RESTORE status line: progress (RST_SEARCHING) or the final
// outcome (RST_MSG, shown for 2 s so it is readable before the page leaves).
void restoreStatus(const char* m, bool done, bool good) {
  rstPhase = done ? RST_MSG : RST_SEARCHING;
  rstMsgGood = good;
  snprintf(restoreMsg, sizeof(restoreMsg), "%s", m);
  draw();
  delay(done ? 2000 : 50);
}

// Phase 7 — row tap on a saved profile (LOCATION page): applies
// the saved location + station configuration (no re-geocoding, no station
// rediscovery) and refetches the weather; the automatic timezone is
// re-resolved from the restored coordinates during that fetch. The
// transient RESTORE LOCATION page reports each step with a centered
// status line (same pattern as the ADD LOCATION status lines) so the
// screen never looks frozen while the settings load and the weather
// fetch runs.
static void restoreProfileRun(int i) {   // renamed: wrapped by restoreProfile() below
  page = PAGE_RESTORE;
  sGrid = 0;
  restoreStatus("LOADING SAVED LOCATION...", false, false);
  if (!profileRestore(i)) {
    restoreStatus("RESTORE FAILED - RETRY", true, false);
    page = PAGE_WEATHER; sGrid = 3 + i;
    draw();
    return;
  }
  // Station configuration came straight from the profile — report it like
  // the ADD LOCATION station-update outcome does.
  if (userSettings.nwsStationId[0]) {
    int nBk = 0;
    for (int k = 0; k < NWS_BACKUP_MAX; k++)
      if (userSettings.nwsStationBackup[k][0]) nBk++;
    char m[40];
    if (nBk > 0) snprintf(m, sizeof(m), "NWS: %s + %d BACKUPS",
                          userSettings.nwsStationId, nBk);
    else         snprintf(m, sizeof(m), "NWS: %s", userSettings.nwsStationId);
    restoreStatus(m, false, false);
  }
  restoreStatus("FETCHING WEATHER...", false, false);
  const bool ok = fetchWeather();   // guarded internally when Wi-Fi is off
  const LocationProfile* p = profileGet(i);
  if (ok && p) {
    char m[40];
    snprintf(m, sizeof(m), "RESTORED: %s", p->name);
    restoreStatus(m, true, true);
  } else {
    restoreStatus("RESTORED - WEATHER FETCH FAILED", true, false);
  }
  page = PAGE_WEATHER;
  sGrid = 2;
  draw();
}

void restoreProfile(int i) {
  if (!profileGet(i)) { draw(); return; }
  // One activity over the restore (settings load + weather refetch).
  ledActivityBegin();
  restoreProfileRun(i);
  ledActivityEnd();
}

// Confirmed board shutdown (POWER OFF on the confirmation page): display
// sleep (tft.sleep(): backlight PWM duty 0 via the existing Light_PWM wiring
// + ST7789 SLPIN), radios off (Wi-Fi disconnected + WIFI_OFF, Bluetooth
// stopped — a no-op when the controller was never started) and deep sleep
// with no wake sources, so board draw stays below the IP5306 battery-pack
// auto-off threshold (~45 mA / ~32 s cutoff). Nothing returns: pressing the
// RESET button (the one closer to the board edge) powers the board back on.
void powerOffBoard() {
  // Brief on-screen confirmation before the display goes dark.
  tft.fillRect(0, HDR_H, 320, 240 - HDR_H, colBg);
  tft.setTextDatum(MC_DATUM);
  tft.setTextSize(2);
  tft.setTextColor(colBgTxt);
  tft.drawString("POWERING OFF...", 160, 133);
  Serial.println("[PWR] power off: display sleep, radios off, deep sleep");
  Serial.flush();
  delay(500);
  ledAllOff();            // status LED dark before the board sleeps
  tft.sleep();            // backlight duty 0 + ST7789 SLPIN (sleep mode)
  WiFi.disconnect(true);  // drop the link and the stored AP session
  WiFi.mode(WIFI_OFF);    // radio fully off
  btStop();               // Bluetooth controller off (safe no-op if unused)
  esp_deep_sleep_start(); // no wake sources; battery button = power/reset
}

// --- Touch routing -------------------------------------------------------

// Row under y (0..4), -1 when outside the row band.
int rowAt(int16_t y) {
  if (y < ROW_Y0) return -1;
  int i = (y - ROW_Y0) / (ROW_H + ROW_GAP);
  int rem = (y - ROW_Y0) % (ROW_H + ROW_GAP);
  if (i < 0 || i > 4 || rem >= ROW_H) return -1;
  return i;
}

// Header button under (x,y): 1 = back, 2 = ">", 3 = "<", 0 = none.
// (Only the paged lists draw the arrows; other pages guard by page.)
int headerBtnAt(int16_t x, int16_t y) {
  if (y > HDR_H) return 0;
  if (x >= BTN_BACK_X && x < BTN_BACK_X + BTN_BACK_W) return 1;
  if (x >= BTN_PREV_X && x < BTN_PREV_X + BTN_NEXT_W) return 3;
  if (x >= BTN_NEXT_X && x < BTN_NEXT_X + BTN_NEXT_W) return 2;
  return 0;
}

void handleTap(int16_t x, int16_t y) {
  // TEMP RANGES preview: any tap closes it and reloads the dashboard
  // outfit (the preview replaced the dog buffer). A drag can never be
  // active here — the preview opens from a completed tap.
  if (page == PAGE_TEMP && tempPreview >= 0) {
    tempPreview = -1;
    refreshDogImage();
    draw();
    return;
  }
  int hb = headerBtnAt(x, y);
  if (hb == 1) {
    switch (page) {
      case PAGE_MAIN:       backToPicker();      break;
      case PAGE_APPEARANCE:
      case PAGE_WEATHER:   ledAdvisoryOff();   // dismiss a pending result
                            profMsg[0] = 0;
                            page = PAGE_MAIN; sGrid = 0; draw(); break;
      case PAGE_POSTAL:     ledAdvisoryOff();   // dismiss the lookup message
                            page = PAGE_WEATHER; sGrid = 1; draw(); break;
      case PAGE_STATIONS:   page = PAGE_MAIN;  sGrid = 3; draw(); break;
      case PAGE_STN_SCAN:   page = PAGE_STATIONS; sGrid = 2; draw(); break;
      case PAGE_SCAN:       page = PAGE_WIFI;  sGrid = 1; draw(); break;
      case PAGE_WIFI:       page = PAGE_MAIN;  sGrid = 2; draw(); break;
      case PAGE_RESTORE:    page = PAGE_WEATHER; sGrid = 2; draw(); break;
      case PAGE_TEMP:       page = PAGE_MAIN;    sGrid = 4; draw(); break;
      case PAGE_CONFIRM: {   // BACK: nothing has been changed yet.
        int t = resetTarget;
        resetTarget = RT_NONE;
        profClearIdx = -1;
        page = (t == RT_WIFI)  ? PAGE_WIFI :
               (t == RT_POWER) ? PAGE_MAIN : PAGE_WEATHER;
        sGrid = 0;
        draw();
        break;
      }
    }
    return;
  }
  if (hb == 2) {   // ">" (SCAN page / location results) / POWER (MAIN)
    if (page == PAGE_MAIN) {   // top-right POWER pill: confirm first
      resetTarget = RT_POWER;
      page = PAGE_CONFIRM;
      draw();
      return;
    }
    if (page == PAGE_SCAN && scanPage < scanPageCount() - 1) {
      scanPage++;
      draw();
    } else if (page == PAGE_POSTAL && postalPhase == PP_RESULTS &&
               geoPage < geoPageCount() - 1) {
      geoPage++;
      sGrid = 0;
      draw();
    } else if (page == PAGE_STN_SCAN && stnPhase == STN_RESULTS &&
               stnPage < stnPageCount() - 1) {
      stnPage++;
      stnCheckPage();      // checks the new page's observations, draws
    } else if (page == PAGE_TEMP && tempPage < 1) {
      tempPage++;
      draw();
    }
    return;
  }
  if (hb == 3) {   // "<" (SCAN page / location results)
    if (page == PAGE_SCAN && scanPage > 0) {
      scanPage--;
      draw();
    } else if (page == PAGE_POSTAL && postalPhase == PP_RESULTS &&
               geoPage > 0) {
      geoPage--;
      sGrid = 0;
      draw();
    } else if (page == PAGE_STN_SCAN && stnPhase == STN_RESULTS &&
               stnPage > 0) {
      stnPage--;
      stnCheckPage();
    } else if (page == PAGE_TEMP && tempPage > 0) {
      tempPage--;
      draw();
    }
    return;
  }
  if (y < HDR_H) return;

  // Red CLEAR / RESET button (bottom of the LOCATION / WI-FI pages; on the
  // confirmation page it performs the reset and returns to the settings
  // page).
  {
    int by = resetBtnY();
    if (by >= 0 && x >= ROW_X && x < ROW_X + ROW_W && y >= by && y < by + RESET_BTN_H) {
      if (page == PAGE_CONFIRM) {
        switch (resetTarget) {
          case RT_LOCATION:
            resetLocation();
            // Phase 7: the location is gone — drop the saved-profile
            // association (the profiles themselves are kept).
            profileClearActive();
            page = PAGE_WEATHER; sGrid = 0;
            break;
          case RT_WIFI:
            doWifiReset();    // sets page + sGrid, draws itself
            break;
          case RT_PROFILE:    // Phase 7: erase the confirmed profile slot.
          {
            const int cidx = profClearIdx;
            ledActivityBegin();
            profileClear(profClearIdx);
            ledActivityEnd();
            profClearIdx = -1;
            snprintf(profMsg, sizeof(profMsg), "PROFILE CLEARED");
            profMsgGood = true;
            ledAdvisoryOff();   // the cleared slot replaces any warning
            page = PAGE_WEATHER; sGrid = 3 + cidx;
            break;
          }
          case RT_POWER:       // confirmed shutdown — never returns
            powerOffBoard();
            break;
        }
        resetTarget = RT_NONE;
        draw();
      } else {
        resetTarget = (page == PAGE_WEATHER) ? RT_LOCATION : RT_WIFI;
        page = PAGE_CONFIRM;
        draw();
      }
      return;
    }
  }

  int r = rowAt(y);
  switch (page) {
    case PAGE_MAIN:
      if (r < 0 || r > 4) return;
      sGrid = r;
      switch (r) {
        case 0: page = PAGE_APPEARANCE; sGrid = 0; draw(); break;
        case 1: page = PAGE_WEATHER;    sGrid = 1; draw(); break;
        case 2: page = PAGE_WIFI;       sGrid = 1; draw();
              // No scan on entry: it runs from the SCAN page (the
              // SCAN NETWORKS row or the RESCAN row) — on demand only.
              break;
        case 3: page = PAGE_STATIONS;   sGrid = 2;
              draw();                   // the lookup starts from the SCAN button
              break;
        case 4: page = PAGE_TEMP;       sGrid = 0; draw(); break;
      }
      break;
    case PAGE_APPEARANCE:
      if (r < 0 || r > 3) return;
      sGrid = r;
      switch (r) {
        case 0: userSettings.theme = (userSettings.theme + 1) % THEME_COUNT;
                saveTheme();
                break;
        case 1: userSettings.useCelsius = !userSettings.useCelsius;
                saveDisplaySettings();
                break;
        case 2: userSettings.use24Hour = !userSettings.use24Hour;
                saveDisplaySettings();
                break;
        case 3: userSettings.dateFormat = (userSettings.dateFormat + 1) % 2;
                saveDisplaySettings();
                break;
      }
      draw();
      break;
    case PAGE_WEATHER:
      // The ADD LOCATION / SAVE CURRENT buttons and the profile rows
      // act; the location display and the bottom status line are
      // display-only.
      if (y >= LOC_ADD_Y && y < LOC_ADD_Y + LOC_BTN_H) {
        sGrid = 1;
        editLocation();
      } else if (y >= LOC_SAVE_Y && y < LOC_SAVE_Y + LOC_BTN_H) {
        sGrid = 2;
        saveCurrentProfile();
      } else {
        int row = -1;
        for (int i = 0; i < PROFILE_MAX; i++) {
          const int ry = PROF_ROW_Y0 + i * (PROF_ROW_H + PROF_GAP);
          if (y >= ry && y < ry + PROF_ROW_H) { row = i; break; }
        }
        if (row < 0) break;
        sGrid = 3 + row;
        if (!profileGet(row)) {
          // EMPTY slot: saving the current location into it.
          saveCurrentProfile();
        } else if (x < ROW_X + PROF_LEFT_W) {
          // Left 75 %: apply the profile.
          restoreProfile(row);
        } else {
          // CLEAR (right 25 %)
          resetTarget = RT_PROFILE;
          profClearIdx = row;
          page = PAGE_CONFIRM;
          draw();
        }
      }
      break;
    case PAGE_POSTAL:
      if (postalPhase != PP_RESULTS) return;   // searching / message: no rows
      if (r < 0 || r >= GEO_PER_PAGE) return;
      {
        int idx = geoPage * GEO_PER_PAGE + r;
        if (idx < geoCount) applyLocation(idx);
      }
      break;
    case PAGE_WIFI:
      // Compact rows 1..4 (row 0 is display-only status).
      r = wifiRowAt(y);
      if (r < 0 || r > 4) return;
      sGrid = r;
      switch (r) {
        case 1:
          // The radio is off by the user's choice: a scan must not silently
          // turn it back on (a join must — explicit intent to connect).
          if (!wifiEnabled()) {
            setStatus("TURN WIFI ON");
            draw();
            break;
          }
          page = PAGE_SCAN;
          scanNetworks();
          break;
        case 2: addNet();             break;
        case 3: toggleRadio();        break;
        case 4: restoreDefault();     break;
      }
      break;
    case PAGE_SCAN:
      if (r == SCAN_PER_PAGE) {        // RESCAN row
        scanNetworks();
        return;
      }
      if (r < 0 || r >= SCAN_PER_PAGE) return;
      {
        int idx = scanPage * SCAN_PER_PAGE + r;
        if (idx < netCount) joinNet(idx);
      }
      break;
    case PAGE_STATIONS:
      // Info page: only the SCAN button (row slot 2) acts; the source line
      // and the selected-station lines are display-only.
      if (r != 2) return;
      sGrid = 2;
      page = PAGE_STN_SCAN;
      sGrid = 0;
      stnDiscover();   // runs the whole lookup, draws itself
      break;
    case PAGE_STN_SCAN:
      if (r == STN_PER_PAGE) {         // REFRESH row
        sGrid = r;
        stnDiscover();
        return;
      }
      if (stnPhase != STN_RESULTS) return;   // searching / message: no rows
      if (r < 0 || r >= STN_PER_PAGE) return;
      {
        const int idx = stnPage * STN_PER_PAGE + r;
        if (idx < stnCount) stnSelect(idx);   // persist + back to STATIONS page
      }
      break;
    case PAGE_TEMP:
      // RESTORE DEFAULTS button: back to the defaults + save.
      if (y >= TMP_RESTORE_Y && y < TMP_RESTORE_Y + TMP_RESTORE_H &&
          x >= ROW_X && x < ROW_X + ROW_W) {
        userSettings.tempExtremeColdMaxF = TEMP_DEF_EXTREME_COLD;
        userSettings.tempVeryColdMaxF    = TEMP_DEF_VERY_COLD;
        userSettings.tempColdMaxF        = TEMP_DEF_COLD;
        userSettings.tempCoolMaxF        = TEMP_DEF_COOL;
        userSettings.tempMildCoolMaxF    = TEMP_DEF_MILD_COOL;
        userSettings.tempMildWarmMaxF    = TEMP_DEF_MILD_WARM;
        saveTempRanges();
        draw();
        return;
      }
      for (int i = 0; i < 3; i++) {
        const int y0 = tempRowY(i);
        if (y < y0 || y >= y0 + TMP_ROW_H) continue;
        const int b = tempPage * 3 + i;
        if (y - y0 < TMP_NAME_H && x >= 14 &&
            x < 14 + txtW(kTempName[b], 2) + 8) {
          // Tap the band name: full screen preview of its outfit.
          tempPreview = b;
          tempPreviewOk = loadDogImage(kTempFile[b]);
          draw();
        } else if (y - y0 >= TMP_TRACK_Y - 3 && x >= TMP_TRACK_L &&
                   x <= TMP_TRACK_R) {
          // Tap the track / knob: the limit jumps to the finger and the
          // drag begins (the value is saved on release).
          tempDrag = b;
          tempDragTo(x);
        }
        return;   // at most one row contains the tap
      }
      break;
  }
}

}  // namespace

// --- Public API ----------------------------------------------------------

void settingsEnterFromPicker() {
  sActive = true;
  page = PAGE_MAIN;
  sGrid = 0;
  scanPage = 0;
  netCount = 0;
  scanning = false;
  tempPage = 0;
  tempDrag = -1;
  tempPreview = -1;
  geoCount = 0;
  geoPage = 0;
  stnReset();
  resetTarget = RT_NONE;
  profClearIdx = -1;
  profMsg[0] = 0;
  profMsgGood = false;
  rstPhase = RST_MSG;
  restoreMsg[0] = 0;
  rstMsgGood = false;
  wifiMsg[0] = 0;
  if (!prefs.getString("ssid", savedSsid, sizeof(savedSsid)))
    savedSsid[0] = 0;
  draw();
}

void settingsEnterWifi() {
  settingsEnterFromPicker();
  page = PAGE_WIFI;
  draw();
}

bool settingsActive() { return sActive; }

void settingsTouch(int16_t x, int16_t y) { handleTap(x, y); }

// TEMP RANGES slider drag (touch.cpp routes finger moves + lift here
// while settingsDragActive()).
bool settingsDragActive() { return tempDrag >= 0; }

void settingsDragMove(int16_t x, int16_t y) {
  if (tempDrag < 0 || page != PAGE_TEMP) return;
  tempDragTo(x);
}

void settingsDragEnd() {
  if (tempDrag < 0) return;
  tempDrag = -1;
  saveTempRanges();   // save on release, not while dragging
}
