#include "ElementScreen.h"
#include "UITask.h"
#include "target.h"   // board.isExternalPowered()
#include <Arduino.h>
#include <RTClib.h>   // DateTime for the status-bar clock

// ---- shared time formatting (honors time_format + utc_offset_min) ----
static void fmtTimePart(NodePrefs* p, const DateTime& dt, char* out, size_t n) {
  int h = dt.hour(), m = dt.minute();
  if (p && p->time_format == 1) {            // 12-hour
    int h12 = h % 12; if (h12 == 0) h12 = 12;
    snprintf(out, n, "%d:%02d%c", h12, m, h < 12 ? 'a' : 'p');
  } else {                                   // 24-hour
    snprintf(out, n, "%02d:%02d", h, m);
  }
}

void uiFormatClock(NodePrefs* p, uint32_t epoch, char* out, size_t n) {
  if (epoch == 0) { strncpy(out, "--:--", n); out[n - 1] = 0; return; }
  uint32_t local = (uint32_t)((int64_t)epoch + (int64_t)(p ? p->utc_offset_min : 0) * 60);
  DateTime dt(local);
  fmtTimePart(p, dt, out, n);
}

void uiFormatDateTime(NodePrefs* p, uint32_t epoch, char* out, size_t n) {
  if (epoch == 0) { strncpy(out, "--", n); out[n - 1] = 0; return; }
  uint32_t local = (uint32_t)((int64_t)epoch + (int64_t)(p ? p->utc_offset_min : 0) * 60);
  DateTime dt(local);
  char t[12];
  fmtTimePart(p, dt, t, sizeof(t));
  snprintf(out, n, "%02d/%02d %s", dt.month(), dt.day(), t);   // mm/dd HH:MM (compact)
}

#ifndef BATT_MIN_MILLIVOLTS
  #define BATT_MIN_MILLIVOLTS 3000
#endif
#ifndef BATT_MAX_MILLIVOLTS
  #define BATT_MAX_MILLIVOLTS 4200
#endif

// 8x9 status glyphs, sized to the size-1 font cap height so they read as the same
// height as the title text. Bit 0x80 = leftmost pixel (MSB-first, matching drawXbm).
// Drawn full-bleed/bold for high contrast on e-ink; tweak a row by editing its bits.
const int ES_ICON_H = 9;                        // glyph height (≈ font caps)
const uint8_t es_muted_icon[] = {               // speaker + small X (muted)
  0b00010000,
  0b00110000,
  0b01110000,
  0b11110101,
  0b11110010,
  0b11110101,
  0b01110000,
  0b00110000,
  0b00010000,
};
const uint8_t es_app_icon[] = {                 // smartphone (companion app connected)
  0b01111110,
  0b01000010,
  0b01000010,
  0b01000010,
  0b01000010,
  0b01000010,
  0b01000010,
  0b01011010,   // home button
  0b01111110,
};
const uint8_t es_gps_icon[] = {                 // navigation arrow (locator cursor)
  0b00011000,
  0b00011000,
  0b00111100,
  0b00111100,
  0b01111110,
  0b01111110,
  0b11100111,
  0b11000011,
  0b00000000,
};
const uint8_t es_bolt_icon[] = {                // charging lightning bolt
  0b00001110,
  0b00011100,
  0b00111000,
  0b01111110,
  0b00001110,
  0b00011100,
  0b00111000,
  0b00110000,
  0b01100000,
};

int ElementScreen::elemTop(int idx) const {
  int y = 0;
  for (int i = 0; i < idx && i < _count; i++) {
    y += _elems[i].height() + SPACING;
  }
  return y;
}

void ElementScreen::ensureFocusVisible() {
  if (_focus < 0) { _scroll_y = 0; return; }
  // scroll up if focus is above the window
  if (elemTop(_focus) < _scroll_y) { _scroll_y = elemTop(_focus); return; }
  // scroll down: smallest start s<=_focus so [s.._focus] fits the viewport
  int s = _focus;
  int used = _elems[_focus].height();
  while (s > 0) {
    int prevH = _elems[s - 1].height() + SPACING;
    if (used + prevH > viewportH()) break;
    used += prevH;
    s--;
  }
  int target = elemTop(s);
  if (target > _scroll_y) _scroll_y = target;
}

void ElementScreen::resetFocus() {
  rebuild();
  _scroll_y = 0;
  _focus = -1;
  for (int i = 0; i < _count; i++) {
    if (_elems[i].selectable()) { _focus = i; break; }
  }
  ensureFocusVisible();
}

void ElementScreen::focusNext() {
  if (_count <= 0) return;
  int base = _focus;
  for (int k = 1; k <= _count; k++) {
    int idx = (((base + k) % _count) + _count) % _count;
    if (_elems[idx].selectable()) { _focus = idx; ensureFocusVisible(); return; }
  }
}

void ElementScreen::focusPrev() {
  if (_count <= 0) return;
  int base = (_focus < 0) ? 0 : _focus;
  for (int k = 1; k <= _count; k++) {
    int idx = (((base - k) % _count) + _count) % _count;
    if (_elems[idx].selectable()) { _focus = idx; ensureFocusVisible(); return; }
  }
}

void ElementScreen::activateFocused() {
  if (_focus >= 0 && _focus < _count) _elems[_focus].activate();
}

bool ElementScreen::handleInput(char c) {
  if (c == KEY_DOWN || c == KEY_SELECT) { focusNext(); return true; }
  if (c == KEY_ENTER) { activateFocused(); return true; }
  return false;
}

// Bottom bar: one glyph per page (in PAGE_* order), the current page reverse-video.
// Keep this array in sync with the enum in Pages.h.
static const char* const PAGE_ICONS[] = {
  "\xF0\x9F\x8F\xA0",   // PAGE_HOME       🏠 house
  "\xE2\x9C\x89",       // PAGE_MESSAGES   ✉ envelope
  "\xF0\x9F\x93\xA1",   // PAGE_MESH       📡 antenna
  "\xF0\x9F\x93\xA5",   // PAGE_RXLOG      📥 inbox (RX)
  "\xF0\x9F\x93\xBB",   // PAGE_RADIO      📻 radio
  "\xF0\x9F\xA7\xAD",   // PAGE_NAV        🧭 compass (navigation + GPS fix)
  "\xE2\x92\xB7",       // PAGE_BLUETOOTH  Ⓑ circled-B
  "\xF0\x9F\x94\x94",   // PAGE_BUZZ       🔔 bell
  "\xF0\x9F\x95\x90",   // PAGE_TIME       🕐 clock
  "\xE2\x8F\xBB",       // PAGE_SHUTDOWN   ⏻ power
};

// ---- shared window chrome (see ElementScreen.h) ----
namespace uichrome {

static const int PANEL_H       = 200;
static const int USABLE_BOTTOM = 192;   // 12 full 16px rows on the 200px panel
static const int DOTS_H        = 16;
static const int VPAD          = (PANEL_H - USABLE_BOTTOM) / 2;   // 4: center the grid

int frameTop()      { return VPAD; }                          // row 0
int frameBottom()   { return VPAD + USABLE_BOTTOM - DOTS_H; }  // row 11 (180)
int contentTop()    { return frameTop() + 16; }               // row 1 (20)
int contentBottom() { return frameBottom(); }                 // 180

// The window chrome's bookend caps: every island sitting IN a double rule (the page
// title, the status cluster, the page-icon strip) is bracketed by these, so the rule
// reads as one continuous line that the island is inset into. Caps sit flush against
// their content -- the glyphs already carry their own side bearing, and a blank column
// on top of that reads as a gap in the chrome rather than a bracket.
static const char* const CAP_L = "\xE2\x95\xA1";   // ╡  rule comes in from the left
static const char* const CAP_R = "\xE2\x95\x9E";   // ╞  rule goes out to the right
static const int CAP_W = 8;                        // box-drawing glyphs are one column

// One column of ═ between adjacent islands, and after the last one, so the top row reads
// as a single rule the islands are inset into rather than as content butted end to end.
static const int RULE_RUN = 8;
static const char* const RULE_H = "\xE2\x95\x90";   // ═

// Erase the rule under an island and bracket it with the caps; returns the x at which the
// island's content starts (just inside the ╡).
static int islandOpen(DisplayDriver& d, int x, int y, int content_w) {
  d.setColor(DisplayDriver::DARK);
  d.fillRect(x, y, CAP_W + content_w + CAP_W, 16);
  d.setColor(DisplayDriver::GREEN);
  d.setCursor(x, y);                     d.print(CAP_L);
  d.setCursor(x + CAP_W + content_w, y); d.print(CAP_R);
  return x + CAP_W;
}

static void ruleRun(DisplayDriver& d, int from, int to, int y) {
  d.setColor(DisplayDriver::LIGHT);
  for (int x = from; x < to; x += 8) { d.setCursor(x, y); d.print(RULE_H); }
}

// Battery level as a single Block-Elements glyph (▁..█): a one-char fuel gauge.
static void batteryGlyph(UITask* task, char out[4]) {
  uint16_t mv = task->getBattMilliVolts();
  int pct = ((int)mv - BATT_MIN_MILLIVOLTS) * 100 / (BATT_MAX_MILLIVOLTS - BATT_MIN_MILLIVOLTS);
  if (pct < 0) pct = 0;
  if (pct > 100) pct = 100;
  int level = (pct * 8 + 50) / 100;
  if (level < 1) level = 1;
  if (level > 8) level = 8;
  out[0] = (char)0xE2; out[1] = (char)0x96; out[2] = (char)(0x80 + level); out[3] = 0;
}

// The top rule's right-hand side: ═╡🔧📱📍⚡▂╞═╡12:34╞═
// Status indicators and the clock are two separate islands wearing the same ╡ ╞ chrome as
// the page title, with a column of rule between them and one after the clock. Within an
// island the glyphs are packed column-adjacent -- the bracket is what separates a group,
// so padding inside one only makes the group read as two.
// Returns the left edge of the leftmost island, i.e. where the caller's rule + title must
// stop.
int statusCluster(DisplayDriver& d, UITask* task, NodePrefs* prefs) {
  d.setTextSize(1);
  const int ty = frameTop();

  char clk[12];
  uiFormatClock(prefs, task->currentEpoch(), clk, sizeof(clk));
  const int cw = d.getTextWidth(clk);

  // Status indicators, left to right, battery gauge last (the charging bolt precedes it).
  const char* icons[6]; DisplayDriver::Color col[6]; int ni = 0;
  if (task->isCLIRescue()) {                      // rescue: companion link suspended
    icons[ni] = "\xF0\x9F\x94\xA7"; col[ni] = DisplayDriver::RED; ni++;   // 🔧
  } else {
    if (!task->isSerialEnabled()) { icons[ni] = "\xF0\x9F\x93\xB5"; col[ni] = DisplayDriver::RED; ni++; }   // 📵
    if (task->hasConnection())    { icons[ni] = "\xF0\x9F\x93\xB1"; col[ni] = DisplayDriver::LIGHT; ni++; } // 📱
  }
  if (task->getGPSState())        { icons[ni] = "\xF0\x9F\x93\x8D"; col[ni] = DisplayDriver::LIGHT; ni++; } // 📍
#ifdef PIN_BUZZER
  if (task->isBuzzerQuiet())      { icons[ni] = "\xF0\x9F\x94\x87"; col[ni] = DisplayDriver::RED;  ni++; }  // 🔇
#endif
  if (board.isExternalPowered())  { icons[ni] = "\xE2\x9A\xA1"; col[ni] = DisplayDriver::GREEN; ni++; }     // ⚡
  char blk[4];
  batteryGlyph(task, blk);
  icons[ni] = blk; col[ni] = DisplayDriver::GREEN; ni++;

  int iw = 0;
  for (int i = 0; i < ni; i++) iw += d.getTextWidth(icons[i]);

  // Lay out right-to-left from the panel edge, then draw.
  const int clock_right = d.width() - RULE_RUN;
  const int clock_left  = clock_right - (CAP_W + cw + CAP_W);
  const int stat_right  = clock_left - RULE_RUN;
  const int stat_left   = stat_right - (CAP_W + iw + CAP_W);

  int x = islandOpen(d, stat_left, ty, iw);
  for (int i = 0; i < ni; i++) {                  // packed: no padding inside the bracket
    d.setColor(col[i]);
    d.setCursor(x, ty);
    d.print(icons[i]);
    x += d.getTextWidth(icons[i]);
  }
  x = islandOpen(d, clock_left, ty, cw);
  d.setColor(DisplayDriver::LIGHT);
  d.setCursor(x, ty);
  d.print(clk);

  ruleRun(d, stat_right, clock_left, ty);         // ═ between the two islands
  ruleRun(d, clock_right, d.width(), ty);         // ═ from the clock to the panel edge
  return stat_left;
}

// Truncate a UTF-8 title to <= maxw px, appending an ellipsis if it doesn't fit.
static void fitTitle(DisplayDriver& d, const char* src, int maxw, char* dst, size_t cap) {
  strncpy(dst, src, cap - 1); dst[cap - 1] = 0;
  if ((int)d.getTextWidth(dst) <= maxw) return;
  const char* ell = "\xE2\x80\xA6";              // …
  int ew = d.getTextWidth(ell);
  size_t len = strlen(dst);
  while (len > 0) {
    size_t nl = len - 1;
    while (nl > 0 && ((unsigned char)dst[nl] & 0xC0) == 0x80) nl--;   // step back a codepoint
    dst[nl] = 0; len = nl;
    if ((int)d.getTextWidth(dst) + ew <= maxw) break;
  }
  if (len + strlen(ell) < cap) strcat(dst, ell);
}

// Draw a horizontal rule at row `y` with an optional ╡ title ╞ bookended into it,
// ellipsized to end by `max_right`. `horiz`/`lcap`/`rcap` pick the line weight:
// double (═ ╡ ╞) for the persistent page chrome, single (─ ┤ ├) for the lighter detail.
static void ruleImpl(DisplayDriver& d, int y, const char* title, int max_right,
                     const char* horiz, const char* lcap, const char* rcap) {
  d.setTextSize(1);
  d.setColor(DisplayDriver::LIGHT);
  for (int x = 0; x < max_right; x += 8) { d.setCursor(x, y); d.print(horiz); }
  if (!title || !title[0]) return;
  const int segx = 8;                            // 1-column lead-in (tight)
  int avail = max_right - segx - CAP_W * 2;      // cap + title + cap, caps flush
  if (avail < 8) return;
  char t[48];
  fitTitle(d, title, avail, t, sizeof(t));
  int tw = d.getTextWidth(t);
  int seg = tw + CAP_W * 2;
  d.setColor(DisplayDriver::DARK);
  d.fillRect(segx, y, seg, 16);                  // erase the rule under the title
  d.setColor(DisplayDriver::GREEN);
  d.setCursor(segx, y);                  d.print(lcap);
  d.setCursor(segx + CAP_W, y);          d.print(t);      // UTF-8 (Unifont) title
  d.setCursor(segx + CAP_W + tw, y);     d.print(rcap);
}

void rule(DisplayDriver& d, int y, const char* title, int max_right) {
  ruleImpl(d, y, title, max_right, RULE_H, CAP_L, CAP_R);   // ═ ╡ ╞
}

void ruleThin(DisplayDriver& d, int y, const char* title, int max_right) {
  ruleImpl(d, y, title, max_right, "\xE2\x94\x80", "\xE2\x94\xA4", "\xE2\x94\x9C");   // ─ ┤ ├
}

void bottomBar(DisplayDriver& d, int cur_page, int page_count) {
  const int y = frameBottom();
  rule(d, y, nullptr, d.width());                // ═ across the whole bottom rule
  int n = page_count;
  if (n <= 1) return;
  const int NICONS = (int)(sizeof(PAGE_ICONS) / sizeof(PAGE_ICONS[0]));
  if (n > NICONS) n = NICONS;
  d.setTextSize(1);
  int total = 0;
  for (int i = 0; i < n; i++) total += d.getTextWidth(PAGE_ICONS[i]);

  // Same bookended-island chrome as the page title: ═╡🏠✉📡…╞═. Both caps this time,
  // since the strip is centred with rule on either side. If the icons are so wide the
  // caps wouldn't fit, drop them rather than clip the strip.
  const int seg = total + CAP_W * 2;             // cap + icons + cap
  const bool caps = seg <= d.width();
  int x = ((d.width() - (caps ? seg : total)) / 2) & ~(GRID_COL - 1);
  if (x < 0) x = 0;
  d.setColor(DisplayDriver::DARK);               // clear the ═ behind the whole island
  d.fillRect(x, y, caps ? seg : total, 16);
  if (caps) {
    d.setColor(DisplayDriver::GREEN);
    d.setCursor(x, y);                     d.print(CAP_L);
    d.setCursor(x + CAP_W + total, y);     d.print(CAP_R);
    x += CAP_W;
  }
  for (int i = 0; i < n; i++) {
    const char* g = PAGE_ICONS[i];
    int gw = d.getTextWidth(g);
    if (i == cur_page) {                          // reverse-video: white glyph on a black cell
      d.setColor(DisplayDriver::LIGHT);
      d.fillRect(x, y, gw, 16);
      d.setColor(DisplayDriver::DARK);
    } else {
      d.setColor(DisplayDriver::LIGHT);
    }
    d.setCursor(x, y);
    d.print(g);
    x += gw;
  }
}

}  // namespace uichrome

// Trackless scrollbar in the reserved last column: a full-block (█) thumb marks the
// scroll position. There's no track line -- the window has no sides -- but the reserved
// column means content never reflows when the thumb appears.
void ElementScreen::drawScrollbar(DisplayDriver& d) {
  int top = contentTop(), vp = viewportH(), ch = contentHeight();
  if (ch <= vp) return;
  static const char* const THUMB = "\xE2\x96\x88";   // █ U+2588
  d.setTextSize(1);
  int x = d.width() - 8;                              // the reserved last column
  int cells = vp / 16;                               // 16px glyph rows in the viewport
  if (cells < 1) cells = 1;
  int thumb_cells = cells * vp / ch;
  if (thumb_cells < 1) thumb_cells = 1;
  int max_off = ch - vp;
  int thumb_start = (max_off > 0) ? (_scroll_y * (cells - thumb_cells) + max_off / 2) / max_off : 0;
  d.setColor(DisplayDriver::LIGHT);
  for (int i = thumb_start; i < thumb_start + thumb_cells && i < cells; i++) {
    d.setCursor(x, top + i * 16);
    d.print(THUMB);                                   // overdraw the rail with the thumb
  }
}

int ElementScreen::render(DisplayDriver& d) {
  rebuild();
  if (_focus >= _count) _focus = (_count > 0) ? _focus % _count : -1;

  int cluster_left = uichrome::statusCluster(d, _task, _prefs);   // cluster on the right of the top rule
  uichrome::rule(d, uichrome::frameTop(), _title, cluster_left);  // top rule + bookended title

  const int top = contentTop();
  const int vp = viewportH();
  const bool hasSB = contentHeight() > vp;
  // No side rails: content spans from the far-left column. The last column is reserved for
  // the scrollbar thumb so nothing reflows when it appears (the thumb floats there without
  // a track, since the sides of the window are gone).
  const int cx = 0;
  const int cw = d.width() - GRID_COL;             // reserve the last column for the thumb

  for (int i = 0; i < _count; i++) {
    int et = elemTop(i);
    int eh = _elems[i].height();
    if (et < _scroll_y) continue;            // above viewport
    if (et + eh > _scroll_y + vp) break;      // below viewport (rest won't fit)
    int ey = top + (et - _scroll_y);
    bool foc = _show_focus && i == _focus;
    if (foc) {                                // reverse-video selection bar (content columns)
      d.setColor(DisplayDriver::LIGHT);
      d.fillRect(cx, ey, cw, eh);
    }
    _elems[i].draw(d, cx, ey, cw, foc);
  }

  if (hasSB) drawScrollbar(d);
  uichrome::bottomBar(d, pageIndex(), pageCount());

  // Wake to re-render on a cadence so time-varying fields (uptime, message
  // relative ages) stay current: faster on USB, slower on battery. endFrame()
  // CRC-gates the panel, so a static page costs only an MCU wake, not a refresh.
  return board.isExternalPowered() ? 10000 : 60000;
}
