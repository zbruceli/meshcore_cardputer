#include <M5Cardputer.h>
#include <codec2.h>
#include "voice.h"
#include "voice_msg.h"

#define SAMPLES     320
#define RATE        8000
#define MAX_FRAMES  (VOICE_MAX_MS / VOICE_FRAME_MS)
#define MIN_FRAMES  10            // shorter: an accidental press
#define ES8311_ADDR 0x18
#define TASK_STACK  (22 * 1024)   // Codec 2 keeps big scratch arrays on the stack

VoiceInfo voice = { .state = V_CLOSED, .vol = 8 };
uint8_t voice_bits[MAX_FRAMES * VM_FRAME_BYTES];

// The task runs the codec and streams samples; starting and stopping the mic and speaker is left to loop(), because
// that talks to the ES8311 on the I2C bus the keyboard uses. voice.state hands over between the two.
static volatile uint8_t& state = voice.state;
static volatile bool key_held, quit, task_done;
static bool task_on, want_rec;
static volatile bool clip_mode;   // playing a received message, not recording one
static uint32_t warm_until;
static int16_t pcm[3][SAMPLES];   // playback: two queued in the driver, one being worked on

// The mic runs at 32 kHz and is filtered down to 8 kHz here. M5Unified's own over_sampling must stay 1: with a mono mic
// it averages every other sample, which spaces the results unevenly and adds false tones only 10-21 dB below the voice.
#define MIC_DIV   4
#define MIC_TAPS  64
static int16_t* mic_buf;          // 2 frames at 32 kHz, allocated while recording is open
static float mic_fir[MIC_TAPS];
static int16_t mic_hist[MIC_TAPS - MIC_DIV];

static void micFilterInit() {     // low-pass at 3.5 kHz, Hamming window
  float sum = 0;
  for (int i = 0; i < MIC_TAPS; i++) {
    float x = i - (MIC_TAPS - 1) / 2.0f, w = 2 * PI * 3500 / (RATE * MIC_DIV);
    mic_fir[i] = sinf(w * x) / x * (0.54f - 0.46f * cosf(2 * PI * i / (MIC_TAPS - 1)));
    sum += mic_fir[i];
  }
  for (int i = 0; i < MIC_TAPS; i++) mic_fir[i] /= sum;
  memset(mic_hist, 0, sizeof(mic_hist));
}

static void micFilter(const int16_t* in, int16_t* out) {   // one frame
  const int H = MIC_TAPS - MIC_DIV;
  for (int n = 0; n < SAMPLES; n++) {
    float v = 0;
    int at = n * MIC_DIV - H;     // before 0: the end of the previous frame
    for (int i = 0; i < MIC_TAPS; i++, at++) v += mic_fir[i] * (at < 0 ? mic_hist[at + H] : in[at]);
    out[n] = constrain((int)lroundf(v), -32768, 32767);
  }
  memcpy(mic_hist, &in[SAMPLES * MIC_DIV - H], sizeof(mic_hist));
}

static void record() {
  const int LEN = SAMPLES * MIC_DIV;
  int16_t f[SAMPLES];
  int n = 0, queued = 2;
  CODEC2* c2 = codec2_create(CODEC2_MODE_1200);
  if (!c2) { state = V_FAILED; return; }
  micFilterInit();
  M5Cardputer.Mic.record(&mic_buf[0], LEN, RATE * MIC_DIV);
  M5Cardputer.Mic.record(&mic_buf[LEN], LEN, RATE * MIC_DIV);
  while (queued && !quit) {
    while ((int)M5Cardputer.Mic.isRecording() >= queued && !quit) vTaskDelay(1);
    queued--;
    int16_t* buf = &mic_buf[(n % 2) * LEN];
    micFilter(buf, f);
    if (key_held && n + 1 + queued < MAX_FRAMES && !quit) {
      M5Cardputer.Mic.record(buf, LEN, RATE * MIC_DIV);
      queued++;
    }
    int peak = 0;
    for (int i = 0; i < SAMPLES; i++) peak = max(peak, abs((int)f[i]));
    voice.peak = peak;
    codec2_encode(c2, &voice_bits[n * VM_FRAME_BYTES], f);
    voice.frames = ++n;
  }
  codec2_destroy(c2);
  while (M5Cardputer.Mic.isRecording() && !quit) vTaskDelay(1);
}

// M5Unified doubles a mono sound at full volume and cuts off what doesn't fit, which sounds harsh. Turn loud frames
// down instead: at once when needed, back up over about a second. gain carries over from frame to frame.
static void limitFrame(int16_t* f, int vol, float& gain) {
  float drive = 2.0f * vol * vol / (VOICE_MAX_VOL * VOICE_MAX_VOL);
  int peak = 1;
  for (int i = 0; i < SAMPLES; i++) peak = max(peak, abs((int)f[i]));
  float fit = min(1.0f, 32000.0f / (peak * drive));
  float next = min(fit, gain + 0.04f);
  if (next < gain) gain = next;   // too loud: from the first sample on
  for (int i = 0; i < SAMPLES; i++) f[i] = f[i] * (gain + (next - gain) * i / SAMPLES);
  gain = next;
}

static void play() {
  float gain = 1;
  int frames = clip_mode ? vmFrames() : voice.frames;
  CODEC2* c2 = codec2_create(clip_mode && vm_clip.env.mode == VM_MODE_1300 ? CODEC2_MODE_1300 : CODEC2_MODE_1200);
  if (!c2) { state = V_FAILED; return; }
  for (int n = 0; n < frames && !quit; n++) {
    int16_t* out = pcm[n % 3];
    while (M5Cardputer.Speaker.isPlaying(0) >= 2 && !quit) vTaskDelay(1);
    codec2_decode(c2, out, clip_mode ? vmFrame(n) : &voice_bits[n * VM_FRAME_BYTES]);
    limitFrame(out, voice.vol, gain);
    M5Cardputer.Speaker.playRaw(out, SAMPLES, RATE, false, 1, 0);
  }
  while (M5Cardputer.Speaker.isPlaying(0) && !quit) vTaskDelay(1);
  codec2_destroy(c2);
}

static void voiceTask(void*) {
  while (!quit) {
    uint8_t s = state;
    if (s == V_REC) record();
    else if (s == V_PLAY) play();
    else { vTaskDelay(5); continue; }
    if (state == s) state = s == V_REC ? V_RECORDED : V_PLAYED;
  }
  task_done = true;
  vTaskDelete(NULL);
}

static bool startTask() {   // allocated only while in use: the stack here, ~34 KB more while the codec runs
  quit = task_done = false;
  return task_on = xTaskCreatePinnedToCore(voiceTask, "voice", TASK_STACK, NULL, 1, NULL, 0) == pdPASS;
}

static void micStart() {
  auto cfg = M5Cardputer.Mic.config();
  cfg.sample_rate = RATE * MIC_DIV;   // the ES8311's usual clock
  cfg.over_sampling = 1;              // see micFilter()
  M5Cardputer.Mic.config(cfg);
  M5Cardputer.Speaker.end();
  bool ok = M5Cardputer.Mic.begin();
  // M5Unified leaves the ES8311's analog gain at 0 dB: too quiet for speech. +9 dB (3 dB per step).
  if (ok) M5.In_I2C.writeRegister8(ES8311_ADDR, 0x14, 0x13, 400000);
  warm_until = millis() + 1200;
  state = ok ? V_WARMUP : V_FAILED;
}

static void speakerStart() {
  M5Cardputer.Mic.end();
  M5Cardputer.Speaker.begin();
}

static void applyVolume() { M5Cardputer.Speaker.setVolume(voice.vol * 255 / VOICE_MAX_VOL); }

void voiceRecord() {
  if (state == V_DONE) { voice.frames = 0; micStart(); }
  want_rec = true;   // starts as soon as the mic is ready, if the key is still down
}

void voiceReplay() {
  if (state != V_DONE) return;
  applyVolume();
  state = V_PLAY;
}

void voiceVolume(int step) {
  voice.vol = constrain(voice.vol + step, 1, VOICE_MAX_VOL);
  if (state == V_PLAY) applyVolume();
}

void voiceClipPlay() {
  if (state != V_CLOSED || !vmComplete()) return;
  clip_mode = true;
  if (!startTask()) { state = V_FAILED; return; }
  speakerStart();
  applyVolume();
  state = V_PLAY;
}

bool voiceClipOn() { return clip_mode; }
void voiceClipStop() { if (clip_mode) quit = true; }

static void closeAudio() {
  quit = true;
  if (task_on && !task_done) return;   // at most one frame of codec work: look again next loop
  task_on = false;
  clip_mode = want_rec = false;
  speakerStart();                      // also stops the mic, which may still write into its buffer
  M5Cardputer.Speaker.setVolume(64);   // M5Unified's default, used by the beeps
  free(mic_buf);
  mic_buf = NULL;
  state = V_CLOSED;
}

void voiceLoop(bool talk, bool key_down) {
  key_held = key_down;
  if (clip_mode) {
    if (state != V_PLAY || quit || talk) closeAudio();
    return;
  }
  if (!talk) {
    if (state != V_CLOSED) closeAudio();
    return;
  }
  switch (state) {
    case V_CLOSED:
      voice.frames = 0;
      mic_buf = (int16_t*)malloc(2 * SAMPLES * MIC_DIV * sizeof(int16_t));
      if (mic_buf && startTask()) micStart(); else state = V_FAILED;
      break;
    case V_WARMUP:
      if ((int32_t)(millis() - warm_until) >= 0) state = V_READY;
      break;
    case V_READY:
      if (want_rec && key_down) { voice.frames = 0; state = V_REC; }
      want_rec = false;
      break;
    case V_RECORDED:
      if (voice.frames < MIN_FRAMES) { voice.frames = 0; state = V_READY; break; }
      speakerStart();
      applyVolume();
      state = V_PLAY;
      break;
    case V_PLAYED:
      M5Cardputer.Speaker.setVolume(64);
      state = V_DONE;
      break;
  }
}
