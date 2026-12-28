#include <Arduino.h>
#include <M5Cardputer.h>
#include <SD.h>
#include <utility/PI4IOE5V6408_Class.hpp>
#include "target.h"

CardputerBoard board;

// As the sosprz fork: default SPIClass (HSPI = SPI3, shared with the display) at SPISettings() = 1 MHz
static SPIClass spi;
CustomSX1262 radio = new Module(P_LORA_NSS, P_LORA_DIO_1, P_LORA_RESET, P_LORA_BUSY, spi, SPISettings());
CardputerRadio radio_driver(radio, board);

void CardputerRadio::setParams(float freq, float bw, uint8_t sf, uint8_t cr) {
  m_freq = freq; m_bw = bw; m_sf = sf; m_cr = cr;
  aside = false;
  aside_ms = 0;
  tune(freq, bw, sf, cr);
}

void CardputerRadio::tune(float freq, float bw, uint8_t sf, uint8_t cr) {
  CustomSX1262Wrapper::setParams(freq, bw, sf, cr);
  // MeshCore 1.16+ uses a 32-symbol preamble at SF<=8; repeaters on 1.15 and older use 16. Here the v1.15
  // companion firmware heard far more of the local mesh, so match the older length.
  radio.setPreambleLength(16);
}

int CardputerRadio::recvRaw(uint8_t* bytes, int sz) {
  int len = CustomSX1262Wrapper::recvRaw(bytes, sz);
  if (len > 0) onRadioRx(bytes, len, getLastSNR());
  return len;
}

bool CardputerRadio::startSendRaw(const uint8_t* bytes, int len) {
  backToMesh();   // never transmit on the second frequency
  if (long_preamble) { idle(); radio.setPreambleLength(32); }
  bool ok = CustomSX1262Wrapper::startSendRaw(bytes, len);
  if (!ok && long_preamble) radio.setPreambleLength(16);
  int at = 2 + (bytes[1] & 63) * ((bytes[1] >> 6) + 1);
  asking = ok && aside_ms && (bytes[0] >> PH_TYPE_SHIFT & PH_TYPE_MASK) == PAYLOAD_TYPE_RAW_CUSTOM && at < len &&
           bytes[at] == 0x72;
  if (ok) onRadioTx(bytes, len);
  return ok;
}

void CardputerRadio::onSendFinished() {
  CustomSX1262Wrapper::onSendFinished();   // in standby now; the next recvRaw() starts receiving
  if (long_preamble) radio.setPreambleLength(16);
  if (!asking) return;
  asking = false;
  tune(MEDIA_FREQ, MEDIA_BW, MEDIA_SF, MEDIA_CR);
  aside = true;
  aside_end = millis() + aside_ms;
  aside_ms = 0;
}

void CardputerRadio::backToMesh() {
  if (!aside) return;
  aside = false;
  idle();
  tune(m_freq, m_bw, m_sf, m_cr);
}

void CardputerRadio::loop() {
  if (!aside) { CustomSX1262Wrapper::loop(); return; }   // (the noise floor is only for the mesh frequency)
  int32_t over = millis() - aside_end;
  if (over >= 500 || (over >= 0 && !isReceivingPacket())) backToMesh();   // let a packet finish
}

ESP32RTCClock fallback_clock;
AutoDiscoverRTCClock rtc_clock(fallback_clock);
CardputerSensors sensors;

void CardputerBoard::begin() {
  ESP32Board::begin();   // Wire on the Grove port (PIN_BOARD_SDA/SCL), battery ADC

  pinMode(PIN_SD_CS, OUTPUT);       // SD card shares the LoRa SPI bus: keep it deselected
  digitalWrite(PIN_SD_CS, HIGH);

  auto cfg = M5.config();
  cfg.internal_imu = false;
  cfg.internal_mic = true;    // only sets its pins; voice.cpp starts it
  M5Cardputer.begin(cfg, true);

  // Cap LoRa-1262: the antenna RF switch is powered from P0 of the PI4IOE5V6408 (0x43, internal I2C)
  m5::PI4IOE5V6408_Class io;
  if (io.begin()) {
    io.setDirection(0, true);
    io.setHighImpedance(0, false);
    io.digitalWrite(0, true);
  } else {
    Serial.println("WARN: Cap LoRa I/O expander not found");
  }
}

uint8_t CardputerBoard::battPercent() {
  int mv = getBattMilliVolts();
  int pct = (mv - 3300) * 100 / (4150 - 3300);
  return constrain(pct, 0, 100);
}

bool radio_init() {
  fallback_clock.begin();
  rtc_clock.begin(Wire);
  if (!radio.std_init(&spi)) return false;

  // As d4rkmen/plai (heard on the Cap LoRa-1262): keep the TCXO running in standby (STDBY_XOSC) instead
  // of RadioLib's STDBY_RC, which stops it before every TX and gives it only 5 ms to restart.
  radio.standbyXOSC = true;
  uint8_t fallback = RADIOLIB_SX126X_RX_TX_FALLBACK_MODE_STDBY_XOSC;
  radio.getMod()->SPIwriteStream(RADIOLIB_SX126X_CMD_SET_RX_TX_FALLBACK_MODE, &fallback, 1);
  radio.standby();
  return true;
}

// ---- GPS: parse NMEA RMC for date + time only ----

void gpsBegin() {
  Serial1.setRxBufferSize(1024);   // 115200 baud and loop() may be busy drawing for a few ms
  Serial1.begin(115200, SERIAL_8N1, PIN_GPS_RX, PIN_GPS_TX);
  gpsOutput(false);   // silent until gpsApply() (Settings > GPS)
}

// The module has no power-enable pin and tracks (~30 mA) whenever it's awake, even with its output off. CASIC
// standby stops the receiver; it wakes when the time is up or on any serial command, prints its start-up banner,
// keeps its settings and has a hot fix within a few seconds.
static void gpsSend(const char* body) {   // "$<body>*<checksum>"
  uint8_t cs = 0;
  for (const char* p = body; *p; p++) cs ^= *p;
  char s[64];
  snprintf(s, sizeof(s), "$%s*%02X\r\n", body, cs);
  Serial1.print(s);
}

void gpsStandby(uint32_t secs) {
  char body[24];
  snprintf(body, sizeof(body), "PCAS12,%u", (unsigned)secs);
  gpsSend(body);
}

// Streams every NMEA sentence by default. Keep only GGA (accuracy) and RMC (time, fix, position) while we want a
// fix, and nothing at all otherwise.
// CASIC PCAS03 fields: GGA,GLL,GSA,GSV,RMC,VTG,ZDA,ANT,DHV,LPS,,,UTC,GST. Not saved on the module.
void gpsOutput(bool on) {
  gpsSend(on ? "PCAS03,1,0,0,0,1,0,0,0,0,0,,,0,0" : "PCAS03,0,0,0,0,0,0,0,0,0,0,,,0,0");
}

static bool nmeaChecksumOk(const char* s) {
  const char* star = strchr(s, '*');
  if (s[0] != '$' || !star) return false;
  uint8_t sum = 0;
  for (const char* p = s + 1; p < star; p++) sum ^= *p;
  return sum == strtoul(star + 1, NULL, 16);
}

static int nmeaFields(const char* s, const char* f[], int max) {   // f[i] = start of field i+1 (after "$..xxx,")
  int n = 0;
  for (const char* p = s; *p && n < max; p++) if (*p == ',') f[n++] = p + 1;
  return n;
}

static double nmeaDeg(const char* v, const char* hemi) {   // "ddmm.mmmm" / "dddmm.mmmm" + N/S/E/W
  double x = atof(v);
  int deg = (int)(x / 100);
  double d = deg + (x - deg * 100) / 60.0;
  return (*hemi == 'S' || *hemi == 'W') ? -d : d;
}

// "$GNRMC,hhmmss.ss,A,lat,N,lon,E,speed,course,ddmmyy,..." -> UTC epoch + position, 0 unless status is A
static uint32_t parseRmc(const char* s, GpsFix& fix) {
  if (strncmp(s + 3, "RMC,", 4) != 0 || !nmeaChecksumOk(s)) return 0;
  const char* f[10];
  int n = nmeaFields(s, f, 10);
  if (n < 10 || f[1][0] != 'A') return 0;
  fix.lat = nmeaDeg(f[2], f[3]);
  fix.lon = nmeaDeg(f[4], f[5]);
  int hh, mi, ss, dd, mo, yy;
  if (sscanf(f[0], "%2d%2d%2d", &hh, &mi, &ss) != 3 || sscanf(f[8], "%2d%2d%2d", &dd, &mo, &yy) != 3) return 0;
  struct tm t = {};
  t.tm_year = yy + 100;   // years since 1900
  t.tm_mon = mo - 1;
  t.tm_mday = dd;
  t.tm_hour = hh;
  t.tm_min = mi;
  t.tm_sec = ss;
  return mktime(&t);      // no TZ is set, so this is UTC
}

// "$GNGGA,time,lat,N,lon,E,quality,sats,hdop,..." -> satellites used and horizontal dilution of precision
static void parseGga(const char* s, float& hdop, uint8_t& sats) {
  if (strncmp(s + 3, "GGA,", 4) != 0 || !nmeaChecksumOk(s)) return;
  const char* f[8];
  if (nmeaFields(s, f, 8) < 8) return;
  sats = atoi(f[6]);
  hdop = f[7][0] != ',' ? atof(f[7]) : 99;
}

static float hdop = 99;
static uint8_t sats = 0;
uint8_t gpsSats() { return sats; }

bool gpsRead(GpsFix& fix, bool& woke) {
  static char line[96];
  static int len = 0;
  bool found = false;
  woke = false;
  while (Serial1.available()) {
    char c = Serial1.read();
    if (c == '\n' || c == '\r') {
      line[len] = 0;
      if (len > 6) {
        GpsFix f;
        if ((f.time = parseRmc(line, f)) != 0) {
          f.hdop = hdop;
          f.sats = sats;
          fix = f;
          found = true;
        } else if (strncmp(line + 3, "GGA,", 4) == 0) {
          parseGga(line, hdop, sats);
        } else if (strncmp(line + 3, "TXT,", 4) == 0 && strstr(line, ",MA=")) {   // "$GPTXT,..,MA=CASGN"
          woke = true;
          hdop = 99;
          sats = 0;
        }
      }
      len = 0;
    } else if (len < (int)sizeof(line) - 1) {
      line[len++] = c;
    }
  }
  return found;
}

// The card slot shares SCK/MOSI/MISO with the radio (begun by radio_init); every transfer sets its own clock in an SPI
// transaction, and everything runs in loop(), so the two never overlap. One open file at a time keeps the heap
// cost to ~10 KB, and only while mounted.
bool sdMount() {
  spi.begin(P_LORA_SCLK, P_LORA_MISO, P_LORA_MOSI);   // no-op once the radio has begun it
  return SD.begin(PIN_SD_CS, spi, 4000000, "/sd", 1) && SD.cardType() != CARD_NONE;
}

void sdUnmount() {
  SD.end();
  pinMode(PIN_SD_CS, OUTPUT);   // deselected, so the card ignores radio traffic
  digitalWrite(PIN_SD_CS, HIGH);
}

// Without a working radio (no Cap fitted) its noise can't be read: use the ESP32's hardware RNG instead.
class HardwareRNG : public mesh::RNG {
public:
  void random(uint8_t* dest, size_t sz) override { esp_fill_random(dest, sz); }
};

mesh::LocalIdentity radio_new_identity() {
  extern bool radio_ok;
  if (!radio_ok) {
    HardwareRNG rng;
    return mesh::LocalIdentity(&rng);
  }
  RadioNoiseListener rng(radio);
  return mesh::LocalIdentity(&rng);
}
