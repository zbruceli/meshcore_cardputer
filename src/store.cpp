#include <SPIFFS.h>
#include "store.h"

#define LAZY_SAVE_MILLIS  5000

Prefs prefs;
uint32_t msg_seq = 0;
uint32_t msg_added = 0;

static Msg msgs[MSG_LOG_SIZE];   // oldest first
static int msg_count = 0;
static uint32_t msgs_save_at = 0;

static bool readFile(const char* path, void* dest, size_t len) {
  File f = SPIFFS.open(path, "r");
  if (!f) return false;
  bool ok = f.read((uint8_t*)dest, len) == len;
  f.close();
  return ok;
}

// A reset, power loss or full flash during a save must never lose the previous file: write "<path>.tmp", check
// it, then swap it in. SPIFFS can't rename onto an existing file, so the old one goes first; recoverFile() finishes
// a swap that a reset interrupted.
static bool writeFile(const char* path, const void* src, size_t len) {
  char tmp[32];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  File f = SPIFFS.open(tmp, "w", true);
  if (!f) return false;
  bool ok = f.write((const uint8_t*)src, len) == len;
  f.close();
  if (!ok) {   // e.g. flash full: keep the old file
    SPIFFS.remove(tmp);
    return false;
  }
  SPIFFS.remove(path);
  return SPIFFS.rename(tmp, path);
}

static void recoverFile(const char* path) {
  char tmp[32];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  if (!SPIFFS.exists(tmp)) return;
  if (SPIFFS.exists(path)) SPIFFS.remove(tmp);   // stopped while writing the temp file: the old file is intact
  else SPIFFS.rename(tmp, path);                  // stopped after removing the old file: the temp file is complete
}

// ---- prefs ----

void prefsDefaults() {
  memset(&prefs, 0, sizeof(prefs));
  prefs.version = PREFS_VERSION;
  prefs.region = REGION_CUSTOM;
  prefs.path_hash_size = 1;
  prefs.freq = LORA_FREQ;
  prefs.bw = LORA_BW;
  prefs.sf = LORA_SF;
  prefs.cr = LORA_CR;
  prefs.tx_power = LORA_TX_POWER;
  prefs.brightness = 2;
  prefs.screen_off = 1;
  prefs.beep = 1;
  prefs.auto_add = (1 << ADV_TYPE_CHAT) | (1 << ADV_TYPE_REPEATER);
  prefs.overwrite = 1;
}

void prefsLoad() {
  prefsDefaults();
  recoverFile("/prefs");
  File f = SPIFFS.open("/prefs", "r");
  if (!f) return;
  f.read((uint8_t*)&prefs, sizeof(prefs));   // a shorter (older) file leaves the newer fields at their defaults
  f.close();
  if (prefs.version != PREFS_VERSION) prefsDefaults();
}

void prefsSave() {
  if (!writeFile("/prefs", &prefs, sizeof(prefs))) Serial.println("prefs save failed");
}

// ---- quick replies ----

char quick[QUICK_COUNT][QUICK_LEN];
static const char* QUICK_DEFAULTS[QUICK_COUNT] = {
  "OK", "Yes", "No", "Thanks!", "On my way", "Running late", "Where are you?", "All good here"
};

int quickCount() {
  int n = 0;
  while (n < QUICK_COUNT && quick[n][0]) n++;
  return n;
}

void quickLoad() {
  recoverFile("/quick");
  if (readFile("/quick", quick, sizeof(quick))) {
    for (int i = 0; i < QUICK_COUNT; i++) quick[i][QUICK_LEN - 1] = 0;
    return;
  }
  memset(quick, 0, sizeof(quick));
  for (int i = 0; i < QUICK_COUNT; i++) StrHelper::strncpy(quick[i], QUICK_DEFAULTS[i], QUICK_LEN);
}

void quickSave() {
  int n = 0;   // pack: drop the gaps left by removed replies
  for (int i = 0; i < QUICK_COUNT; i++) {
    if (!quick[i][0]) continue;
    if (i != n) memcpy(quick[n], quick[i], QUICK_LEN);
    n++;
  }
  for (int i = n; i < QUICK_COUNT; i++) memset(quick[i], 0, QUICK_LEN);
  if (!writeFile("/quick", quick, sizeof(quick))) Serial.println("quick save failed");
}

// ---- rooms ----

static RoomRec rooms[ROOM_COUNT];

static int roomFind(const uint8_t key[]) {
  for (int i = 0; i < ROOM_COUNT; i++) if (memcmp(rooms[i].key, key, sizeof(rooms[i].key)) == 0) return i;
  return -1;
}

static void roomsWrite() {
  if (!writeFile("/rooms", rooms, sizeof(rooms))) Serial.println("rooms save failed");
}

static void roomDrop(int i) {
  memmove(&rooms[i], &rooms[i + 1], (ROOM_COUNT - 1 - i) * sizeof(RoomRec));
  memset(&rooms[ROOM_COUNT - 1], 0, sizeof(RoomRec));
}

void roomsLoad() {
  recoverFile("/rooms");
  if (!readFile("/rooms", rooms, sizeof(rooms))) memset(rooms, 0, sizeof(rooms));
  for (int i = 0; i < ROOM_COUNT; i++) rooms[i].pass[ROOM_PASS_LEN - 1] = 0;
}

const RoomRec& roomAt(int i) { return rooms[i]; }

const char* roomPass(const uint8_t key[]) {
  int i = roomFind(key);
  return i < 0 ? NULL : rooms[i].pass;
}

void roomSave(const uint8_t key[], const char* pass) {
  int i = roomFind(key);
  if (i >= 0 && strcmp(rooms[i].pass, pass) == 0) return;
  if (i < 0) {
    static const uint8_t FREE[6] = {};
    i = roomFind(FREE);
    if (i < 0) { roomDrop(0); i = ROOM_COUNT - 1; }
  }
  memcpy(rooms[i].key, key, sizeof(rooms[i].key));
  StrHelper::strncpy(rooms[i].pass, pass, ROOM_PASS_LEN);
  roomsWrite();
}

void roomForget(const uint8_t key[]) {
  int i = roomFind(key);
  if (i < 0) return;
  roomDrop(i);
  roomsWrite();
}

// ---- muted conversations ----

static uint8_t mutes[MUTE_COUNT][CONV_ID_LEN];

static int muteFind(const uint8_t conv[]) {
  for (int i = 0; i < MUTE_COUNT; i++) if (memcmp(mutes[i], conv, CONV_ID_LEN) == 0) return i;
  return -1;
}

void mutesLoad() {
  recoverFile("/muted");
  if (!readFile("/muted", mutes, sizeof(mutes))) memset(mutes, 0, sizeof(mutes));
}

bool isMuted(const uint8_t conv[]) { return muteFind(conv) >= 0; }

bool setMuted(const uint8_t conv[], bool on) {
  static const uint8_t FREE[CONV_ID_LEN] = {};
  int i = muteFind(conv);
  if ((i >= 0) == on) return true;
  if (on && (i = muteFind(FREE)) < 0) return false;
  memcpy(mutes[i], on ? conv : FREE, CONV_ID_LEN);
  if (!writeFile("/muted", mutes, sizeof(mutes))) Serial.println("mutes save failed");
  return true;
}

// ---- contacts ----

struct ContactRec {   // on-flash form of ContactInfo (minus the cached shared secret)
  uint8_t  pub_key[PUB_KEY_SIZE];
  char     name[32];
  uint8_t  type, flags, out_path_len;
  uint8_t  out_path[MAX_PATH_SIZE];
  uint32_t last_advert_timestamp, lastmod;
  int32_t  gps_lat, gps_lon;
};

bool contactsLoad(BaseChatMesh& mesh) {
  File f = SPIFFS.open("/contacts", "r");
  if (!f) return false;
  ContactRec r;
  while (f.read((uint8_t*)&r, sizeof(r)) == sizeof(r)) {
    ContactInfo c;
    memset(&c, 0, sizeof(c));
    c.id = mesh::Identity(r.pub_key);
    memcpy(c.name, r.name, sizeof(c.name));
    c.type = r.type;
    c.flags = r.flags;
    c.out_path_len = r.out_path_len;
    memcpy(c.out_path, r.out_path, sizeof(c.out_path));
    c.last_advert_timestamp = r.last_advert_timestamp;
    c.lastmod = r.lastmod;
    c.gps_lat = r.gps_lat;
    c.gps_lon = r.gps_lon;
    if (!mesh.addContact(c)) break;
  }
  f.close();
  return true;
}

// ---- channels ----

bool channelsLoad(BaseChatMesh& mesh) {
  ChannelDetails chs[8];   // pre-v0.3 /channels: always 8 records (the limit then), whatever it is now
  if (!readFile("/channels", chs, sizeof(chs))) return false;
  for (int i = 0; i < 8; i++) mesh.setChannel(i, chs[i]);
  return true;
}

// ---- message log ----

int msgCount() { return msg_count; }

Msg* msgAt(int i) { return &msgs[i]; }

static void msgRemove(int i) {
  memmove(&msgs[i], &msgs[i + 1], (msg_count - i - 1) * sizeof(Msg));
  msg_count--;
}

Msg* msgAdd() {
  if (msg_count == MSG_LOG_SIZE) {
    // evict the oldest message of the conversation with the most messages,
    // so a busy Public channel can't push out a quiet DM thread
    int victim = 0, most = 0;
    for (int i = 0; i < msg_count; i++) {
      int n = 0;
      for (int j = i; j < msg_count; j++) n += memcmp(msgs[j].conv, msgs[i].conv, CONV_ID_LEN) == 0;
      if (n > most) { most = n; victim = i; }
    }
    msgRemove(victim);
  }
  Msg* m = &msgs[msg_count++];
  memset(m, 0, sizeof(*m));
  msg_seq++;
  msg_added++;
  msgsChanged();
  return m;
}

void msgsChanged() { msgs_save_at = millis() + LAZY_SAVE_MILLIS; }

void msgsDeleteConv(const uint8_t conv[]) {
  for (int i = msg_count - 1; i >= 0; i--) {
    if (memcmp(msgs[i].conv, conv, CONV_ID_LEN) == 0) msgRemove(i);
  }
  setMuted(conv, false);
  msg_seq++;
  msgsChanged();
  storeFlush();   // now: switched off before the lazy save, a channel just left would come back as "?"
}

void msgsLoad() {
  recoverFile("/msgs");
  File f = SPIFFS.open("/msgs", "r");
  if (!f) return;
  while (msg_count < MSG_LOG_SIZE && f.read((uint8_t*)&msgs[msg_count], sizeof(Msg)) == sizeof(Msg)) {
    Msg& m = msgs[msg_count++];
    if (m.status == ST_SENDING) m.status = ST_FAILED;   // retries don't survive a reboot
  }
  f.close();
}

static void msgsSave() {
  if (!writeFile("/msgs", msgs, msg_count * sizeof(Msg))) Serial.println("msgs save failed");
}

// ---- housekeeping ----

void storeLoop() {
  uint32_t now = millis();
  if (msgs_save_at && (int32_t)(now - msgs_save_at) >= 0) {
    msgs_save_at = 0;
    msgsSave();
  }
}

void storeFlush() {
  if (!msgs_save_at) return;
  msgs_save_at = 0;
  msgsSave();
}

void storeWipe() {
  SPIFFS.format();
  ESP.restart();
}
