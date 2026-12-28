#pragma once
// Voice messages in the VE3 format shared with MeshCore SAR, MeshCore Open TAK, WadaMesh and Meck. No hardware code.
//   DM text        "VE3:<session>:<mode>:<packets>:<seconds>", base36
//   raw request    0x72, session (4), flags, our key prefix (6), count, packet numbers
//   raw audio      0x56, session (4), packet number, Codec 2 frames  (0x57: the same + 1 changing byte at the end)
// The phone apps send the session big-endian, Meck little-endian. The audio is NOT encrypted, only the DM is.
#include <stddef.h>
#include <stdint.h>

#define VM_MODE_1200    1       // what we send
#define VM_MODE_1300    3       // MeshCore SAR's default: played only
#define VM_FRAME_BYTES  6       // 40 ms at 1200
#define VM_PKT_BYTES    156     // most audio in a packet (150, 154 or 156 are in use)
#define VM_MAX_PACKETS  34      // 30 s, the longest MeshCore SAR records, at 1300
#define VM_MAX_HOPS     8       // longest return route a request can carry
#define VM_REQ_MAX      (13 + VM_MAX_PACKETS + 16 + 1 + VM_MAX_HOPS)

struct VoiceEnv {
  uint32_t sid;
  uint8_t  mode, total;
  uint16_t secs;
  bool     copy;                // a Codec 2 copy the sender makes when first asked, which takes it a few seconds
};
struct VoiceClip {              // the one clip kept in memory
  VoiceEnv env;                 // total 0 = none
  uint8_t  got;                 // packets received
  uint8_t  len[VM_MAX_PACKETS]; // 0 = missing
  uint8_t  data[VM_MAX_PACKETS][VM_PKT_BYTES];
  uint8_t  asks;                // requests built
  uint8_t  salt;
  bool     le;                  // this sender uses little-endian session numbers
};
extern VoiceClip vm_clip;

// "VM1:..." is the same for Mimi, a codec too big for us (MeshCore Open TAK): env is then the Codec 2 copy we can ask for.
bool vmParse(const char* text, VoiceEnv& env);
inline int  vmFrameBytes(uint8_t mode) { return mode == VM_MODE_1200 ? VM_FRAME_BYTES : mode == VM_MODE_1300 ? 7 : 0; }   // 40 ms, 0 = can't play
inline bool vmPlayable(const VoiceEnv& e) { return vmFrameBytes(e.mode) && e.total <= VM_MAX_PACKETS; }
void vmStart(const VoiceEnv& env, uint8_t salt);        // forget the clip in memory and expect this one
bool vmPacket(const uint8_t* p, int len);               // raw payload in; true = a new part of the clip
inline bool vmComplete() { return vm_clip.env.total && vm_clip.got == vm_clip.env.total; }
// Builds the next request, returns its length. route = our path to the sender, 1 byte per hop (NULL: leave it out)
int  vmRequest(uint8_t* out, const uint8_t* self_key, const uint8_t* route = NULL, int hops = 0);
int  vmFrames();
const uint8_t* vmFrame(int n);                          // Codec 2 frame n of a complete clip

// ---- sent messages: kept in memory so the other side can fetch them (the last few, until power off)
#define VM_OUT_COUNT   4
#define VM_OUT_CHUNK   156      // MeshCore Open TAK and the WadaMesh fork drop any other size, except in the last packet
#define VM_OUT_PACKETS 5
#define VM_OUT_SENDS   8        // most times one packet is sent
struct VoiceOut {
  uint32_t sid;
  uint8_t  to[6];               // the only one served: public key prefix
  uint16_t bytes;               // 0 = free
  uint8_t  sends[VM_OUT_PACKETS];
  uint8_t  data[VM_OUT_PACKETS * VM_OUT_CHUNK];
  uint8_t  total() const { return (bytes + VM_OUT_CHUNK - 1) / VM_OUT_CHUNK; }
};
extern VoiceOut vm_out[VM_OUT_COUNT];
struct VoiceReq { int slot; uint8_t mask; bool salt_ok, le; };   // mask: packets wanted

int  vmOutAdd(uint32_t sid, const uint8_t* to, const uint8_t* bits, int bytes);   // replaces the oldest, returns the slot
void vmOutText(int slot, char* s, int sz);                        // the "VE3:..." message
int  vmOutFind(uint32_t sid);                                     // slot, or -1
bool vmParseRequest(const uint8_t* p, int len, VoiceReq& r);      // for one of our messages, from its recipient
bool vmIsTextRequest(const char* text);                           // "VR3:...": never shown in a chat
bool vmParseTextRequest(const char* text, const uint8_t* from, VoiceReq& r);   // from = the sender's public key
int  vmOutPacket(const VoiceReq& r, int i, uint8_t* out);         // builds audio packet i, 0 = sent too often
