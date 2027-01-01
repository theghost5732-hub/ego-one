// tests/audio_check.cpp — a tiny command-line driver around ego_audio so the
// Python side can be checked against the C++ the device actually runs.
//
//   audio_check <token> <boot-hex> <hostSalt-hex> <deviceSalt-hex> open-mic <frame-hex>...
//   audio_check <token> <boot-hex> <hostSalt-hex> <deviceSalt-hex> seal-mic <seq> <samples-hex>...
//   audio_check <token> <boot-hex> <hostSalt-hex> <deviceSalt-hex> confirm
//
// open-mic prints "OK <seq> <samples hex>" or "REJECT" per frame.
// seal-mic prints the sealed frame in hex.
// confirm prints the device's confirm MAC in hex.
//
// MIT, copyright Mohamed Rabia. Part of M19 Robotics.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../firmware/EGO_One_Alpha_v0_9_0/ego_audio.h"
#include "../firmware/EGO_One_Alpha_v0_9_0/ego_auth.h"

static bool parseSalt(const char* hex, uint8_t out[ego::audio::kSaltLength]) {
  return hex != nullptr && strlen(hex) == ego::audio::kSaltLength * 2 &&
         ego::auth::decodeHex(hex, out, ego::audio::kSaltLength);
}

static void printHex(const uint8_t* data, size_t length) {
  static const char* digits = "0123456789abcdef";
  for (size_t i = 0; i < length; ++i) {
    putchar(digits[data[i] >> 4]);
    putchar(digits[data[i] & 0x0f]);
  }
}

int main(int argc, char** argv) {
  if (argc < 6) {
    fprintf(stderr, "usage: audio_check <token> <boot-hex> <hostSalt> <deviceSalt> <mode> ...\n");
    return 2;
  }
  const char* token = argv[1];
  const uint32_t boot = (uint32_t)strtoul(argv[2], nullptr, 16);
  uint8_t hostSalt[ego::audio::kSaltLength];
  uint8_t deviceSalt[ego::audio::kSaltLength];
  if (!parseSalt(argv[3], hostSalt) || !parseSalt(argv[4], deviceSalt)) {
    fprintf(stderr, "bad salt\n");
    return 2;
  }

  // The driver is the device: it seals microphone frames and opens speaker
  // frames. beginDevice and beginHost derive the same keys, so the choice only
  // documents intent.
  ego::audio::Session device;
  if (!device.beginDevice(token, boot, hostSalt, deviceSalt)) {
    fprintf(stderr, "bad token\n");
    return 2;
  }

  const char* mode = argv[5];
  if (strcmp(mode, "confirm") == 0) {
    uint8_t confirm[ego::audio::kConfirmLength];
    device.confirmTag(confirm);
    printHex(confirm, sizeof(confirm));
    printf("\n");
    return 0;
  }
  if (strcmp(mode, "seal-mic") == 0 && argc >= 8) {
    const uint16_t sequence = (uint16_t)strtoul(argv[6], nullptr, 10);
    const char* samplesHex = argv[7];
    // The samples arrive as the exact bytes that must appear on the wire, so a
    // round trip through this driver is byte-identical and the Python side can
    // compare hex strings directly.
    const size_t count = strlen(samplesHex) / 4;
    int16_t samples[ego::audio::kMaxSamples];
    if (count == 0 || count > ego::audio::kMaxSamples) return 2;
    uint8_t raw[ego::audio::kMaxSamples * 2];
    if (!ego::auth::decodeHex(samplesHex, raw, count * 2)) return 2;
    memcpy(samples, raw, count * 2);
    uint8_t frame[ego::audio::kMaxFrameLength];
    const size_t length = device.sealMic(sequence, (uint16_t)count, samples, frame,
                                        sizeof(frame));
    if (length == 0) return 1;
    printHex(frame, length);
    printf("\n");
    return 0;
  }
  if (strcmp(mode, "open-mic") == 0) {
    for (int i = 6; i < argc; ++i) {
      const char* frameHex = argv[i];
      const size_t bytes = strlen(frameHex) / 2;
      uint8_t frame[ego::audio::kMaxFrameLength + 8];
      if (bytes > sizeof(frame) || !ego::auth::decodeHex(frameHex, frame, bytes)) {
        printf("REJECT\n");
        continue;
      }
      int16_t samples[ego::audio::kMaxSamples];
      uint16_t sequence = 0;
      uint16_t count = 0;
      if (!device.openMic(frame, bytes, &sequence, &count, samples)) {
        printf("REJECT\n");
        continue;
      }
      printf("OK %u ", (unsigned)sequence);
      printHex((const uint8_t*)samples, (size_t)count * 2);
      printf("\n");
    }
    return 0;
  }
  fprintf(stderr, "unknown mode\n");
  return 2;
}
