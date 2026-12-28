#pragma once
// Voice audio: records a short voice message (Codec 2 at 1200 bit/s) and plays messages. No mesh code here.
// The microphone and the speaker share I2S clock pins, so one is stopped before the other starts.
#include <stdint.h>

#define VOICE_MAX_MS    5000
#define VOICE_FRAME_MS  40       // 320 samples at 8 kHz = 6 bytes
#define VOICE_MAX_VOL   10

// V_WARMUP: the mic needs ~1 s. V_DONE: a recording is there (it has been played back)
enum { V_CLOSED, V_WARMUP, V_READY, V_REC, V_RECORDED, V_PLAY, V_PLAYED, V_DONE, V_FAILED };
struct VoiceInfo {
  uint8_t state;                 // V_*
  uint8_t vol;                   // playback volume, 1-VOICE_MAX_VOL
  int     frames;                // recorded
  int     peak;                  // loudest sample of the last frame, 0-32767
};
extern VoiceInfo voice;
extern uint8_t voice_bits[];                // the recording: voice.frames * 6 bytes

void voiceLoop(bool talk, bool key_down);   // from uiLoop. talk = the recording screen is showing: mic on
void voiceRecord();                         // while the key is held, then plays it back
void voiceReplay();
void voiceClipPlay();                       // play the received message (voice_msg.h), whatever the screen
void voiceClipStop();
bool voiceClipOn();                         // playing it
void voiceVolume(int step);                 // +1 / -1, also while playing
inline bool voiceOpen() { return voice.state != V_CLOSED; }   // the audio hardware is taken: no beeps
