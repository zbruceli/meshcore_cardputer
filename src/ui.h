#pragma once
// Pager-style UI: 16px status bar, 6 rows of 8x16 text, 16px key-hint bar. Four colours from a theme.

#include <M5Cardputer.h>

// Colour schemes (RGB565). Selection is inverse (bg on fg), so any 4-colour scheme works on every screen.
struct Theme { const char* name; uint16_t bg, fg, dim, alert; };
extern const Theme THEMES[];
extern const int NUM_THEMES;
extern const Theme* theme;   // the current one, from prefs.theme (themeApply)
void themeApply();

// Canvas colours: indexes into its 4-bit palette, which themeApply() fills from the theme (16 KB instead of 65 KB).
// Drawing straight to M5Cardputer.Display needs theme->bg etc. instead.
constexpr uint16_t C_BG = 0, C_FG = 1, C_DIM = 2, C_ALERT = 3;   // C_ALERT: errors, low battery

#define SCR_W     240
#define ROW_H     16
#define BODY_Y    18
#define BODY_ROWS 6
#define HINT_Y    119
#define COLS      30       // 240 / 8

enum KeyCode { K_NONE, K_CHAR, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_ENTER, K_BACK, K_DEL, K_TAB };
struct Key { uint8_t code; char ch; bool fn; };

enum Screen { S_REGION, S_EDIT, S_TZ, S_CONFIRM, S_INBOX, S_CHAT, S_CONTACTS, S_REPEATERS, S_CONTACT, S_RADIO, S_SETTINGS,
              S_TEST, S_PACKET, S_QUICK, S_TRACE, S_RADAR };

extern M5Canvas canvas;
extern const uint8_t BRIGHTNESS_LEVELS[4];
extern const uint16_t SCREEN_OFF_SECS[6];   // 0 = never
extern bool radio_ok;
#define BATT_EMPTY_MV  3300   // power off below this (the 0 % mark); warnings at 10 % and 5 %
extern uint32_t loop_max_ms;   // longest loop() since the test tab's stats reset

// ui.cpp: primitives
void drawStatus(const char* title);
void drawHints(const char* hints);
void drawRow(int row, bool sel, const char* left, const char* right = NULL, uint16_t color = C_FG);
void listMove(int& sel, int& top, int count, const Key& k);
bool editText(char* buf, int max_len, const Key& k);
int  inputRows(const char* buf, int max_rows);
void drawInput(int row, const char* buf, int rows = 1);
void toast(const char* text);
void fmtTime(char* dest, uint32_t ts);
void fmtAge(char* dest, uint32_t ts);
extern const lgfx::BDFfont FontLatin8x16;   // the UI font (font_latin.h, scripts/make_font.py)
int  fitText(char* dest, size_t size, const char* src, int max_cols);   // UTF-8 the font shows, one column each
int  utf8Len(const char* s);                       // characters
const char* utf8Skip(const char* s, int chars);

// ui_screens.cpp
void go(Screen s);
void screenDraw();
void screenKey(const Key& k);
bool screenShowsConv(const uint8_t conv[]);
bool screenVoice();  // the voice recording screen is showing
bool screenTick();   // every loop while the display is on: true = redraw

void uiSplash();   // right after board.begin(): something on screen while storage is set up
void powerOffScreen(bool empty);   // message, then power off (main.cpp powerOff); empty = the battery ran out
void powerOff();                   // main.cpp: deep sleep until G0
void uiBegin();
void applyBrightness();
void beepPlay(int kind);   // SET Beep sound 1-3, 0 = silent
bool uiLoop();      // true while the display is off
