// Decodes a Stages firmware-update WAV with the bootloader's own QPSK
// demodulator and packet decoder (stm_audio_bootloader/qpsk), following the
// receive loop in stages/bootloader/bootloader.cc, and checks that the
// result matches the .bin byte for byte.
//
// Build from the eurorack/ folder:
//   c++ -std=c++11 -O2 -I. -o /tmp/verify_wav \
//     ../superstage/firmware/tools/verify_wav.cc \
//     stm_audio_bootloader/qpsk/demodulator.cc \
//     stm_audio_bootloader/qpsk/packet_decoder.cc stmlib/utils/crc32.cc
//   /tmp/verify_wav build/stages/stages.wav build/stages/stages.bin [gain]
//
// `gain` scales the signal before the bootloader's 16 -> 12 bit conversion
// (1.0 = a full-scale WAV reaching the ADC at unity gain).

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "stm_audio_bootloader/qpsk/demodulator.h"
#include "stm_audio_bootloader/qpsk/packet_decoder.h"

using namespace stm_audio_bootloader;

// Parameters from stages/bootloader/bootloader.cc (STM32F37x page size).
const double kSampleRate = 48000.0;
const double kModulationRate = 6000.0;
const double kBitRate = 12000.0;
const size_t kPageSize = 2048;

static std::vector<uint8_t> ReadFile(const char* path) {
  std::vector<uint8_t> data;
  FILE* f = std::fopen(path, "rb");
  if (!f) { std::perror(path); std::exit(2); }
  uint8_t buffer[4096];
  size_t n;
  while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0) {
    data.insert(data.end(), buffer, buffer + n);
  }
  std::fclose(f);
  return data;
}

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: %s file.wav file.bin [gain]\n", argv[0]);
    return 2;
  }
  const std::vector<uint8_t> wav = ReadFile(argv[1]);
  std::vector<uint8_t> expected = ReadFile(argv[2]);
  const float gain = argc > 3 ? std::atof(argv[3]) : 1.0f;
  while (expected.size() % kPageSize) expected.push_back(0xff);

  // Find the "data" chunk (16-bit mono PCM).
  size_t pos = 12, data_start = 0, data_size = 0;
  while (pos + 8 <= wav.size()) {
    const uint32_t size = wav[pos + 4] | (wav[pos + 5] << 8) |
        (wav[pos + 6] << 16) | (uint32_t(wav[pos + 7]) << 24);
    if (!std::memcmp(&wav[pos], "data", 4)) {
      data_start = pos + 8;
      data_size = size;
      break;
    }
    pos += 8 + size;
  }
  if (!data_start) { std::fprintf(stderr, "no data chunk\n"); return 2; }
  const size_t num_samples = data_size / 2;

  static Demodulator demodulator;
  static PacketDecoder decoder;
  decoder.Init(1000, true);
  demodulator.Init(
      kModulationRate / kSampleRate * 4294967296.0,
      kSampleRate / kModulationRate,
      2.0 * kSampleRate / kBitRate);
  demodulator.SyncCarrier(true);
  decoder.Reset();

  std::vector<uint8_t> received;
  std::vector<uint8_t> page;
  size_t packets = 0;
  bool done = false, error = false;
  size_t sample_index = 0;
  while (!done && !error && sample_index < num_samples) {
    // The DAC interrupt pushes samples while the main loop decodes.
    for (int k = 0; k < 32 && sample_index < num_samples; ++k, ++sample_index) {
      const size_t p = data_start + 2 * sample_index;
      int32_t sample = int16_t(wav[p] | (wav[p + 1] << 8));
      sample = int32_t(sample * gain);
      if (sample < -32768) sample = -32768;
      if (sample > 32767) sample = 32767;
      demodulator.PushSample(2048 + (sample >> 6));
    }
    if (demodulator.state() == DEMODULATOR_STATE_OVERFLOW) {
      std::printf("demodulator overflow at sample %zu\n", sample_index);
      error = true;
      break;
    }
    demodulator.ProcessAtLeast(32);
    while (demodulator.available() && !error && !done) {
      switch (decoder.ProcessSymbol(demodulator.NextSymbol())) {
        case PACKET_DECODER_STATE_OK:
          page.insert(page.end(), decoder.packet_data(),
                      decoder.packet_data() + kPacketSize);
          ++packets;
          if (page.size() == kPageSize) {
            received.insert(received.end(), page.begin(), page.end());
            page.clear();
            decoder.Reset();
            demodulator.SyncCarrier(false);
          } else {
            decoder.Reset();
            demodulator.SyncDecision();
          }
          break;
        case PACKET_DECODER_STATE_ERROR_CRC:
        case PACKET_DECODER_STATE_ERROR_SYNC:
          std::printf("decoder error after %zu packets\n", packets);
          error = true;
          break;
        case PACKET_DECODER_STATE_END_OF_TRANSMISSION:
          done = true;
          break;
        default:
          break;
      }
    }
  }

  // VERIFY_DUMP=file.bin: also write what was received.
  if (const char* dump = std::getenv("VERIFY_DUMP")) {
    if (FILE* f = std::fopen(dump, "wb")) {
      std::fwrite(received.data(), 1, received.size(), f);
      std::fclose(f);
    }
  }
  const bool match = received == expected;
  std::printf("gain %.2f: %zu packets, %zu bytes received, %zu expected, "
              "end-of-transmission %s, %s\n",
              gain, packets, received.size(), expected.size(),
              done ? "seen" : "NOT seen", match ? "MATCH" : "MISMATCH");
  return (match && done && !error) ? 0 : 1;
}
