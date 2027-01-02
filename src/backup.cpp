#include <SD.h>
#include <SPIFFS.h>
#include <SHA256.h>
#include "backup.h"
#include "chat_client.h"
#include "store.h"
#include "target.h"
#include "wardrive.h"

#define BK_DIR    "/bruce-meshcore"
#define BK_FILE   BK_DIR "/backup.bin"
#define BK_OLD    BK_DIR "/backup-old.bin"
#define BK_TMP    BK_DIR "/backup.tmp"
#define BK_MARK   "/restore"     // flash: the restored files are complete under their temporary names
#define NAME_LEN  24
#define MAX_LEN   200000

static const char* const FILES[] = { "/identity/_main.id", "/prefs", "/prefs.json", "/contacts3", "/channels2", "/quick",
                                     "/rooms", "/muted", "/msgs" };
#define NUM_FILES (int)(sizeof(FILES) / sizeof(FILES[0]))
#define MSGS_IDX  (NUM_FILES - 1)
#define REQUIRED  0x07           // identity and both prefs: nothing works without them

static const char* NO_CARD = "No SD card (FAT32 needed)";
static const char* CARD_WRITE = "SD card not writable or full";
static const char* DAMAGED = "Backup is damaged";

static const char* mountCard() {
  if (wd.on) return "Stop the wardrive log first";
  if (sdMount()) return NULL;
  sdUnmount();
  return NO_CARD;
}

// a reset between the two renames in backupSave() leaves only the previous one
static const char* onCard() { return SD.exists(BK_FILE) ? BK_FILE : BK_OLD; }

static void stagedName(char* dest, int i) { sprintf(dest, "/rst%d", i); }

static bool put(File& f, SHA256& sha, const void* data, size_t len) {
  sha.update(data, len);
  return f.write((const uint8_t*)data, len) == len;
}

static bool get(File& f, SHA256& sha, void* data, size_t len) {
  if (f.read((uint8_t*)data, len) != len) return false;
  sha.update(data, len);
  return true;
}

static const char* readHdr(File& f, SHA256& sha, BackupHdr& h) {
  if (!get(f, sha, &h, sizeof(h)) || memcmp(h.magic, "BMCB", 4) != 0) return DAMAGED;
  if (h.version != 1) return "Backup needs newer firmware";
  h.name[sizeof(h.name) - 1] = 0;
  return NULL;
}

// Reads the whole backup and checks it. With stage, also writes its files to flash under temporary names.
static const char* readBackup(const char* path, bool stage, uint16_t& mask) {
  File f = SD.open(path, FILE_READ);
  if (!f) return "No backup on the card";
  SHA256 sha;
  BackupHdr h;
  const char* err = readHdr(f, sha, h);
  mask = 0;
  while (!err) {
    char name[NAME_LEN];
    uint32_t len;
    uint8_t buf[512];
    if (!get(f, sha, name, sizeof(name)) || !get(f, sha, &len, 4) || name[NAME_LEN - 1] || len > MAX_LEN) { err = DAMAGED; break; }
    if (!name[0]) break;
    int idx = 0;
    while (idx < NUM_FILES && strcmp(FILES[idx], name) != 0) idx++;   // not found: from a newer version, skipped
    File out;
    if (stage && idx < NUM_FILES) {
      char tmp[12];
      stagedName(tmp, idx);
      out = SPIFFS.open(tmp, "w", true);
      if (!out) err = "Device storage is full";
    }
    while (len && !err) {
      size_t n = min(len, (uint32_t)sizeof(buf));
      if (!get(f, sha, buf, n)) err = DAMAGED;
      else if (out && out.write(buf, n) != n) err = "Device storage is full";
      len -= n;
    }
    if (out) out.close();
    if (idx < NUM_FILES) mask |= 1 << idx;
  }
  if (!err) {
    uint8_t want[32], have[32];
    sha.finalize(have, 32);
    if (f.read(want, 32) != 32 || memcmp(want, have, 32) != 0 || (mask & REQUIRED) != REQUIRED) err = DAMAGED;
  }
  f.close();
  return err;
}

const char* backupInfo(BackupHdr& h) {
  const char* err = mountCard();
  if (err) return err;
  File f = SD.open(onCard(), FILE_READ);
  SHA256 sha;
  err = f ? readHdr(f, sha, h) : "No backup on the card";
  if (f) f.close();
  sdUnmount();
  return err;
}

static bool writeBackup(bool msgs) {
  File f = SD.open(BK_TMP, FILE_WRITE);
  if (!f) return false;
  SHA256 sha;
  BackupHdr h = {};
  memcpy(h.magic, "BMCB", 4);
  h.version = 1;
  h.has_msgs = msgs;
  h.time = client.clockSynced() ? client.now() : 0;
  memcpy(h.id, client.selfPubKey(), sizeof(h.id));
  StrHelper::strncpy(h.name, client.node().node_name, sizeof(h.name));
  bool ok = put(f, sha, &h, sizeof(h));
  for (int i = 0; i < NUM_FILES && ok; i++) {
    if (i == MSGS_IDX && !msgs) continue;
    File in = SPIFFS.open(FILES[i], "r");
    if (!in || !in.size()) continue;   // never saved: defaults (SPIFFS also opens missing files, as empty ones)
    char name[NAME_LEN] = {};
    strcpy(name, FILES[i]);
    uint32_t len = in.size();
    uint8_t buf[512];
    ok = put(f, sha, name, sizeof(name)) && put(f, sha, &len, 4);
    while (len && ok) {
      size_t n = min(len, (uint32_t)sizeof(buf));
      ok = in.read(buf, n) == n && put(f, sha, buf, n);
      len -= n;
    }
    in.close();
  }
  uint8_t end[NAME_LEN + 4] = {}, hash[32];
  ok = ok && put(f, sha, end, sizeof(end));
  sha.finalize(hash, 32);
  ok = ok && f.write(hash, 32) == 32;
  f.close();
  return ok;
}

const char* backupSave(bool msgs) {
  const char* err = mountCard();
  if (err) return err;
  client.saveContacts();   // the engine and the message log save a few seconds late
  storeFlush();
  uint16_t mask;
  if ((!SD.exists(BK_DIR) && !SD.mkdir(BK_DIR)) || !writeBackup(msgs) || readBackup(BK_TMP, false, mask)) {
    SD.remove(BK_TMP);
    err = CARD_WRITE;
  } else {
    if (SD.exists(BK_FILE)) {
      SD.remove(BK_OLD);
      SD.rename(BK_FILE, BK_OLD);
    }
    if (!SD.rename(BK_TMP, BK_FILE)) err = CARD_WRITE;
  }
  sdUnmount();
  return err;
}

const char* backupRestore() {
  const char* err = mountCard();
  if (err) return err;
  uint16_t mask;
  const char* path = onCard();
  err = readBackup(path, false, mask);          // all of it, before touching the flash
  if (!err) err = readBackup(path, true, mask);
  sdUnmount();
  if (!err) {
    File f = SPIFFS.open(BK_MARK, "w", true);      // from here on the next boot completes it
    if (!f || f.write((uint8_t*)&mask, 2) != 2) err = "Device storage is full";
    if (f) f.close();
  }
  if (!err) ESP.restart();
  SPIFFS.remove(BK_MARK);
  for (int i = 0; i < NUM_FILES; i++) {
    char tmp[12];
    stagedName(tmp, i);
    SPIFFS.remove(tmp);
  }
  return err;
}

// Moves the restored files into place. Safe to interrupt: a reset here just runs it again, and a file already moved
// has no temporary one left. Files the backup doesn't have go back to their defaults, except the message history.
void backupFinishRestore() {
  if (!SPIFFS.exists(BK_MARK)) return;
  uint16_t mask = 0;
  File f = SPIFFS.open(BK_MARK, "r");
  bool ok = f && f.read((uint8_t*)&mask, 2) == 2 && (mask & REQUIRED) == REQUIRED;   // no: reset while writing it
  if (f) f.close();
  for (int i = 0; i < NUM_FILES && ok; i++) {
    char tmp[12];
    stagedName(tmp, i);
    if (!(mask & (1 << i))) {
      if (i != MSGS_IDX) SPIFFS.remove(FILES[i]);
    } else if (SPIFFS.exists(tmp)) {
      SPIFFS.remove(FILES[i]);
      SPIFFS.rename(tmp, FILES[i]);
    }
  }
  SPIFFS.remove(BK_MARK);
  Serial.printf("restore from SD: %s\n", ok ? "done" : "incomplete, ignored");
}
