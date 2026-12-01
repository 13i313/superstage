// Runs the Stages Settings / ChunkStorage code from the Superstage branch
// against a simulated flash (see settings_test.py), to check what happens on
// the first boot after flashing over other firmware.
// Build from the eurorack/ folder (TC = the toolchain's bin/ directory,
// D = ../superstage/firmware/tools/settings_test):
//   $TC/arm-none-eabi-g++ -std=gnu++11 -O2 -Wall -Werror -fshort-enums -I.
//     -DGCC_ARMCM4 -DSTM32F37X -DARM_MATH_CM4 -D__FPU_PRESENT -DAPPLICATION
//     -DF_CPU=72000000L -DF_CRYSTAL=8000000L -DHSE_VALUE=8000000L
//     -DUSE_STDPERIPH_DRIVER -DSYSCLK_FREQ_72MHz=72000000L
//     -Istmlib/third_party/STM -Istmlib/third_party/STM/CMSIS/CM3_f37x
//     -Istmlib/third_party/STM/CMSIS/CM3_f37x/startup/gcc
//     -Istmlib/third_party/STM/STM32F37x_StdPeriph_Driver/inc
//     -mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16
//     -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections
//     --specs=nano.specs --specs=nosys.specs -nostartfiles
//     -T $D/settings_test.ld -Wl,--gc-sections -Wl,-u,prepare -Wl,-u,boot
//     $D/settings_test.cc stages/settings.cc -o $D/settings_test.elf -lm
#include <cstring>

#include "stages/settings.h"

using namespace stages;

// RAM-backed flash: the emulator maps the settings pages as plain memory.
extern "C" {
void FLASH_Unlock(void) { }
FLASH_Status FLASH_ErasePage(uint32_t address) {
  for (uint32_t i = 0; i < PAGE_SIZE / 4; ++i) {
    reinterpret_cast<volatile uint32_t*>(address)[i] = 0xffffffff;
  }
  return FLASH_COMPLETE;
}
FLASH_Status FLASH_ProgramWord(uint32_t address, uint32_t data) {
  *reinterpret_cast<volatile uint32_t*>(address) = data;
  return FLASH_COMPLETE;
}
}

namespace {

const uint32_t kFlashStart = 0x08004000;
const uint32_t kFlashEnd = 0x08008000;

struct Header { uint32_t tag; uint16_t size; uint16_t checksum; };

uint16_t Checksum(const void* data, size_t size) {
  uint16_t sum = 0;
  const char* bytes = static_cast<const char*>(data);
  while (size--) sum += *bytes++;
  return sum ^ 0xffff;
}

uint32_t WriteChunk(uint32_t address, uint32_t tag, const void* data, uint16_t size) {
  Header h = { tag, size, Checksum(data, size) };
  memcpy(reinterpret_cast<void*>(address), &h, sizeof(h));
  memcpy(reinterpret_cast<void*>(address + sizeof(h)), data, size);
  return address + sizeof(h) + ((size + 3) & ~3u);
}

void Erase() {
  for (uint32_t a = kFlashStart; a < kFlashEnd; a += PAGE_SIZE) FLASH_ErasePage(a);
}

// A module someone calibrated: values near, but not equal to, the defaults.
PersistentData Calibrated() {
  PersistentData p;
  memset(&p, 0, sizeof(p));
  for (size_t i = 0; i < kNumChannels; ++i) {
    p.channel_calibration_data[i].adc_offset = 0.0123f + 0.001f * i;
    p.channel_calibration_data[i].adc_scale = -1.0042f;
    p.channel_calibration_data[i].dac_offset = 32712.5f - i;
    p.channel_calibration_data[i].dac_scale = -32190.25f;
  }
  return p;
}

Settings settings;

int CalibrationKept() {
  const PersistentData expected = Calibrated();
  for (size_t i = 0; i < kNumChannels; ++i) {
    const ChannelCalibrationData& a = settings.calibration_data(i);
    const ChannelCalibrationData& b = expected.channel_calibration_data[i];
    if (a.adc_offset != b.adc_offset || a.adc_scale != b.adc_scale ||
        a.dac_offset != b.dac_offset || a.dac_scale != b.dac_scale) {
      return 0;
    }
  }
  return 1;
}

}  // namespace

extern "C" {

// Scenario 0: blank flash (a brand-new module).
// Scenario 1: stock Stages / Superstage layout (8-byte State).
// Scenario 2: Qiemem v1.3 layout (14-byte State: uint16 segments + 2 bytes).
void prepare(int scenario) {
  Erase();
  if (scenario == 0) return;
  const PersistentData p = Calibrated();
  uint32_t a = WriteChunk(kFlashStart, PersistentData::tag, &p, sizeof(p));
  if (scenario == 1) {
    State s;
    memset(&s, 0, sizeof(s));
    s.segment_configuration[2] = 1;
    s.superstage = 0x80;
    WriteChunk(a, State::tag, &s, sizeof(s));
  } else {
    uint8_t qiemem_state[14];
    memset(qiemem_state, 0, sizeof(qiemem_state));
    qiemem_state[13] = 3;  // multimode
    WriteChunk(a, State::tag, qiemem_state, sizeof(qiemem_state));
  }
}

// Returns bit 0 = Settings::Init() result (1 = not treated as new),
// bit 1 = calibration kept, bit 2 = superstage byte from flash.
int boot() {
  const bool ok = settings.Init();
  return (ok ? 1 : 0) | (CalibrationKept() << 1) |
      ((settings.state().superstage == 0x80) << 2);
}

void _start() { while (1) { } }

}
