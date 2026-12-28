#include <stdio.h>
#include <string.h>
#include "voice_msg.h"

VoiceClip vm_clip;

static bool base36(const char*& p, uint32_t max, uint32_t& out) {   // one field, up to ':' or the end
  uint64_t v = 0;
  const char* start = p;
  for (; *p && *p != ':'; p++) {
    char c = *p | 0x20;   // lower case; digits stay as they are
    if (c >= '0' && c <= '9') v = v * 36 + (c - '0');
    else if (c >= 'a' && c <= 'z') v = v * 36 + (c - 'a' + 10);
    else return false;
    if (v > max) return false;
  }
  out = (uint32_t)v;
  return p > start;
}

bool vmParse(const char* text, VoiceEnv& env) {
  bool mimi = strncmp(text, "VM1:", 4) == 0;
  if (!mimi && strncmp(text, "VE3:", 4) != 0) return false;
  const char* p = text + 4;
  uint32_t v[4];
  static const uint32_t MAX[4] = { 0xFFFFFFFF, 255, 255, 600 };
  char num[32];                               // without the word or caption that may follow "VM1:..."
  if (mimi) {
    int n = strcspn(p, " \n");
    if (n >= (int)sizeof(num)) return false;
    memcpy(num, p, n);
    num[n] = 0;
    p = num;
  }
  for (int i = 0; i < 4; i++) {
    if (!base36(p, MAX[i], v[i]) || *p != (i < 3 ? ':' : 0)) return false;
    p++;
  }
  if (v[2] == 0) return false;
  if (mimi) {                                 // MeshCore Open TAK's rule for the copy (voice_wire.dart)
    if (v[1] != 32) return false;
    if (v[3] == 0) v[3] = 1;
    v[0] ^= 0xC2C20000 ^ v[3];
    v[1] = VM_MODE_1200;
    v[2] = (v[3] * 150 + 155) / 156;
    if (v[2] > 255) v[2] = 255;               // too long to play anyway
  }
  env = { v[0], (uint8_t)v[1], (uint8_t)v[2], (uint16_t)v[3], mimi };
  return true;
}

void vmStart(const VoiceEnv& env, uint8_t salt) {
  memset(&vm_clip, 0, sizeof(vm_clip));
  vm_clip.env = env;
  vm_clip.salt = salt;
}

bool vmPacket(const uint8_t* p, int len) {
  if (len < 7 || (p[0] != 0x56 && p[0] != 0x57) || !vm_clip.env.total || !vmPlayable(vm_clip.env)) return false;
  int n = len - 6 - (p[0] == 0x57 ? 1 : 0);
  uint32_t be = (uint32_t)p[1] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 8 | p[4];
  uint32_t le = (uint32_t)p[4] << 24 | (uint32_t)p[3] << 16 | (uint32_t)p[2] << 8 | p[1];
  if (be != vm_clip.env.sid && le != vm_clip.env.sid) return false;
  if (p[5] >= vm_clip.env.total || vm_clip.len[p[5]]) return false;
  int frame = vmFrameBytes(vm_clip.env.mode);
  if (n < frame || n > VM_PKT_BYTES || n % frame) return false;
  vm_clip.le = be != vm_clip.env.sid;
  memcpy(vm_clip.data[p[5]], &p[6], n);
  vm_clip.len[p[5]] = n;
  vm_clip.got++;
  return true;
}

// The first request asks for everything. Later ones list what's missing, and repeat one number a varying number of
// times: repeaters drop a packet identical to one they have seen.
// The route is for MediaMesh devices: the WadaMesh fork can't answer along a stored route with 2-byte hashes and drops
// the request. MeshCore SAR drops requests that have one.
int vmRequest(uint8_t* out, const uint8_t* self_key, const uint8_t* route, int hops) {
  VoiceClip& c = vm_clip;
  // no answer to three requests: maybe a Meck, which has the other byte order (and only sends 1200)
  bool le = c.got ? c.le : !route && c.asks % 4 == 3 && c.env.mode == VM_MODE_1200 && !c.env.copy;
  out[0] = 0x72;
  for (int i = 0; i < 4; i++) out[1 + i] = c.env.sid >> (le ? 8 * i : 24 - 8 * i);
  out[5] = 0x02;                              // we understand 0x57
  memcpy(&out[6], self_key, 6);
  int n = 0;
  if (c.asks || c.got) {
    out[5] |= 0x01;
    for (int i = 0; i < c.env.total; i++) if (!c.len[i]) out[13 + n++] = i;
    int again = n ? out[13 + (c.salt >> 4) % n] : 0;
    for (int i = 0; n && i <= (c.salt & 15); i++) out[13 + n++] = again;
    c.salt++;
  }
  out[12] = n;
  c.asks++;
  int len = 13 + n;
  if (route && hops <= VM_MAX_HOPS) {
    out[5] |= 0x04;
    out[len++] = hops;
    memcpy(&out[len], route, hops);
    len += hops;
  }
  return len;
}

int vmFrames() {
  if (!vmPlayable(vm_clip.env)) return 0;
  int n = 0;
  for (int i = 0; i < vm_clip.env.total && i < VM_MAX_PACKETS; i++) n += vm_clip.len[i] / vmFrameBytes(vm_clip.env.mode);
  return n;
}

const uint8_t* vmFrame(int n) {
  int frame = vmFrameBytes(vm_clip.env.mode);
  for (int i = 0; i < vm_clip.env.total && i < VM_MAX_PACKETS; i++) {
    int k = vm_clip.len[i] / frame;
    if (n < k) return &vm_clip.data[i][n * frame];
    n -= k;
  }
  return NULL;
}

// ---- sent messages

VoiceOut vm_out[VM_OUT_COUNT];
static int out_next;

int vmOutAdd(uint32_t sid, const uint8_t* to, const uint8_t* bits, int bytes) {
  int slot = out_next++ % VM_OUT_COUNT;
  VoiceOut& o = vm_out[slot];
  memset(&o, 0, sizeof(o));
  if (bytes > (int)sizeof(o.data)) bytes = sizeof(o.data);
  o.sid = sid;
  o.bytes = bytes;
  memcpy(o.to, to, sizeof(o.to));
  memcpy(o.data, bits, bytes);
  return slot;
}

void vmOutText(int slot, char* s, int sz) {
  const VoiceOut& o = vm_out[slot];
  char sid[8];
  int n = sizeof(sid) - 1;
  sid[n] = 0;
  uint32_t v = o.sid;
  do sid[--n] = "0123456789abcdefghijklmnopqrstuvwxyz"[v % 36]; while (v /= 36);
  snprintf(s, sz, "VE3:%s:%d:%d:%d", &sid[n], VM_MODE_1200, o.total(), (o.bytes + 149) / 150);   // 150 bytes a second
}

int vmOutFind(uint32_t sid) {
  for (int i = 0; i < VM_OUT_COUNT; i++) if (vm_out[i].bytes && vm_out[i].sid == sid) return i;
  return -1;
}

bool vmParseRequest(const uint8_t* p, int len, VoiceReq& r) {
  if (len < 13 || p[0] != 0x72) return false;
  uint32_t be = (uint32_t)p[1] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 8 | p[4];
  uint32_t le = (uint32_t)p[4] << 24 | (uint32_t)p[3] << 16 | (uint32_t)p[2] << 8 | p[1];
  r.slot = vmOutFind(be);
  r.le = r.slot < 0;
  if (r.le) r.slot = vmOutFind(le);
  if (r.slot < 0 || memcmp(&p[6], vm_out[r.slot].to, 6) != 0) return false;
  int total = vm_out[r.slot].total();
  r.salt_ok = p[5] & 0x02;
  r.mask = (1 << total) - 1;
  if (p[5] & 0x01) {   // only the listed ones
    r.mask = 0;
    for (int i = 0; i < p[12] && 13 + i < len; i++) if (p[13 + i] < total) r.mask |= 1 << p[13 + i];
  }
  return r.mask != 0;
}

// "VR3:{sid}:{a | m<ranges>}:{their key prefix, hex}", ranges like m1-3.7, numbers in base 36. MeshCore Open TAK and the
// WadaMesh fork send this as a DM when their raw request can't be sent or brings nothing.
bool vmIsTextRequest(const char* text) { return strncmp(text, "VR3:", 4) == 0; }

static bool base36(const char*& p, uint32_t& v) {
  int n = 0;
  for (v = 0; n < 7; p++, n++) {
    int d = *p >= '0' && *p <= '9' ? *p - '0' : *p >= 'a' && *p <= 'z' ? *p - 'a' + 10 : -1;
    if (d < 0) break;
    v = v * 36 + d;
  }
  return n > 0;
}

bool vmParseTextRequest(const char* text, const uint8_t* from, VoiceReq& r) {
  uint32_t sid, a, b;
  if (!vmIsTextRequest(text)) return false;
  const char* p = text + 4;
  if (!base36(p, sid) || *p++ != ':') return false;
  r.slot = vmOutFind(sid);
  r.salt_ok = r.le = false;
  if (r.slot < 0 || memcmp(from, vm_out[r.slot].to, 6) != 0) return false;
  uint8_t all = (1 << vm_out[r.slot].total()) - 1;
  r.mask = 0;
  if (*p == 'a') { r.mask = all; p++; }
  else if (*p == 'm') {
    do {
      p++;
      if (!base36(p, a)) return false;
      b = a;
      if (*p == '-') { p++; if (!base36(p, b)) return false; }
      for (uint32_t i = a; i <= b && i < 8; i++) r.mask |= 1 << i;
    } while (*p == '.');
    r.mask &= all;
  }
  return *p == ':' && r.mask != 0;
}

int vmOutPacket(const VoiceReq& r, int i, uint8_t* out) {
  VoiceOut& o = vm_out[r.slot];
  if (i >= o.total() || o.sends[i] >= VM_OUT_SENDS) return 0;
  bool salt = r.salt_ok && o.sends[i];   // a resend must differ, or repeaters drop it
  int at = i * VM_OUT_CHUNK, n = o.bytes - at < VM_OUT_CHUNK ? o.bytes - at : VM_OUT_CHUNK;
  out[0] = salt ? 0x57 : 0x56;
  for (int b = 0; b < 4; b++) out[1 + b] = o.sid >> (r.le ? 8 * b : 24 - 8 * b);
  out[5] = i;
  memcpy(&out[6], &o.data[at], n);
  if (salt) out[6 + n] = o.sends[i];
  o.sends[i]++;
  return 6 + n + salt;
}
