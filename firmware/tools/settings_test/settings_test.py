#!/usr/bin/env python3
# Boots the Stages settings code (settings_test.elf) in the Unicorn ARM
# emulator against simulated flash, for three starting points: blank flash,
# stock/Superstage settings, and Qiemem v1.3 settings.
# Usage: python3 settings_test.py settings_test.elf [label]
import sys

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_SP, UC_ARM_REG_LR,
                               UC_CPU_ARM_CORTEX_M4)


def main():
  path = sys.argv[1]
  label = sys.argv[2] if len(sys.argv) > 2 else path
  uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
  uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M4)
  uc.mem_map(0x08000000, 0x40000)   # flash, settings pages included
  uc.mem_map(0x20000000, 0x10000)   # RAM
  uc.mem_map(0xE000E000, 0x1000)    # SCB (FPU enable)
  uc.mem_write(0xE000ED88, (0xF << 20).to_bytes(4, 'little'))
  symbols = {}
  with open(path, 'rb') as f:
    elf = ELFFile(f)
    for segment in elf.iter_segments():
      if segment['p_type'] == 'PT_LOAD' and segment['p_filesz']:
        uc.mem_write(segment['p_vaddr'], segment.data())
    for sym in elf.get_section_by_name('.symtab').iter_symbols():
      symbols[sym.name] = sym['st_value']
  halt = symbols['_start'] & ~1

  def call(name, arg=0):
    uc.reg_write(UC_ARM_REG_R0, arg)
    uc.reg_write(UC_ARM_REG_SP, 0x20008000)
    uc.reg_write(UC_ARM_REG_LR, halt | 1)
    uc.emu_start(symbols[name] | 1, halt)
    return uc.reg_read(UC_ARM_REG_R0)

  def describe(r):
    return '%s, calibration %s' % (
        'normal boot' if r & 1 else 'FACTORY TEST (treated as new)',
        'kept' if r & 2 else 'defaults')

  print(label)
  for scenario, name in ((0, 'blank flash (new module)'),
                         (1, 'stock / Superstage settings'),
                         (2, 'Qiemem v1.3 settings')):
    call('prepare', scenario)
    first = call('boot')
    second = call('boot')  # power-cycle: flash as the first boot left it
    print('  %-28s first boot: %s' % (name, describe(first)))
    print('  %-28s next boot:  %s%s' % (
        '', describe(second),
        ', Superstage flag kept' if scenario == 1 and second & 4 else ''))


if __name__ == '__main__':
  main()
