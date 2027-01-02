#pragma once
// Backup to the SD card and back, for a device used without a phone or computer: identity, settings, contacts and
// channels, and the message history if asked. One file, checked before it is used. It holds the private key and the
// room passwords unencrypted.

#include <Arduino.h>

// /bruce-meshcore/backup.bin (the one before it: backup-old.bin). Frozen: old backups must stay readable.
// BackupHdr, then per file [name:24] [length:4] [data], a record with an empty name, SHA-256 of everything before it.
struct BackupHdr {
  char     magic[4];    // "BMCB"
  uint8_t  version;     // 1
  uint8_t  has_msgs;
  uint8_t  reserved[2];
  uint32_t time;        // 0 = the clock wasn't set
  uint8_t  id[4];       // start of the public key
  char     name[32];
};

const char* backupInfo(BackupHdr& h);      // what's on the card. NULL = ok, else why not (fits a row)
const char* backupSave(bool msgs);         // NULL = saved and read back
const char* backupRestore();               // restarts into the restored data; returns only if it can't
void backupFinishRestore();                // at boot, before anything reads the files
