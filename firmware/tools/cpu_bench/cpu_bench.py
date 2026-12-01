#!/usr/bin/env python3
# Estimates the Stages CPU load of the Superstage engine without hardware.
#
# Runs Engine::Process from bench.elf (built with the firmware's exact
# compiler flags) in the Unicorn ARM emulator, counts every executed
# instruction, and weights it with Cortex-M4 cycle costs from the ARM
# Cortex-M4 TRM (FPU divide/sqrt 14, VMLA 3, loads 2, taken branches 3, ...).
# The STM32F373 runs from flash with 2 wait states and only a prefetch
# buffer, so the high estimate adds 30 % on top. This is an estimate, not a
# measurement: use -DSUPERSTAGE_PROFILE on the module for the real number.
#
# Usage: python3 cpu_bench.py bench.elf path/to/arm-none-eabi-objdump [CASE]
# With CASE (a substring of a case label), runs only that case and prints
# where its cycles go, by source line (addr2line next to objdump).

import re
import subprocess
import sys

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_SP, UC_ARM_REG_LR,
                               UC_CPU_ARM_CORTEX_M4)

CPU_HZ = 72e6
SAMPLE_RATE = 31250.0
BLOCK = 8
CYCLES_PER_BLOCK = CPU_HZ * BLOCK / SAMPLE_RATE  # 18432


def cycle_cost(mnemonic, operands):
  m = mnemonic.split('.')[0]
  if m in ('vdiv', 'vsqrt'):
    return 14
  if m in ('vmla', 'vmls', 'vnmla', 'vnmls', 'vfma', 'vfms'):
    return 3
  if m in ('vldr', 'vstr', 'vmov') and m != 'vmov':
    return 2
  if m in ('vldmia', 'vldmdb', 'vstmia', 'vstmdb', 'vpush', 'vpop', 'push',
           'pop', 'ldmia', 'ldm', 'stmia', 'stm', 'stmdb', 'ldmdb'):
    return 1 + operands.count(',') + 1
  if m.startswith('ldr') or m.startswith('vldr'):
    return 2
  if m in ('sdiv', 'udiv'):
    return 6
  if m.startswith('b') and m not in ('bic', 'bics', 'bfi', 'bfc'):
    return 3  # taken; not-taken branches are rarer in hot loops
  if m in ('cbz', 'cbnz', 'tbb', 'tbh'):
    return 3
  return 1


def main():
  elf_path, objdump = sys.argv[1], sys.argv[2]
  costs = {}
  for line in subprocess.run([objdump, '-d', '--no-show-raw-insn', elf_path],
                             capture_output=True, text=True).stdout.splitlines():
    m = re.match(r'\s+([0-9a-f]+):\s+(\S+)\s*(.*)', line)
    if m:
      costs[int(m.group(1), 16)] = cycle_cost(m.group(2), m.group(3))

  uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
  uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M4)
  uc.mem_map(0x08000000, 0x40000)
  uc.mem_map(0x20000000, 0x10000)
  symbols = {}
  with open(elf_path, 'rb') as f:
    elf = ELFFile(f)
    for segment in elf.iter_segments():
      if segment['p_type'] == 'PT_LOAD' and segment['p_filesz']:
        uc.mem_write(segment['p_vaddr'], segment.data())
    for sym in elf.get_section_by_name('.symtab').iter_symbols():
      symbols[sym.name] = sym['st_value']
  # Enable the FPU (CPACR) the way the Stages startup code does.
  try:
    uc.mem_map(0xE000E000, 0x1000)
  except Exception:
    pass
  uc.mem_write(0xE000ED88, (0xF << 20).to_bytes(4, 'little'))

  stats = {'insns': 0, 'cycles': 0}
  per_address = {}
  profile = len(sys.argv) > 3

  def hook(uc, address, size, user_data):
    c = costs.get(address, 1)
    stats['insns'] += 1
    stats['cycles'] += c
    if profile:
      per_address[address] = per_address.get(address, 0) + c

  uc.hook_add(UC_HOOK_CODE, hook)
  halt = symbols['_start'] & ~1

  def call(name, *args):
    regs = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3]
    for reg, value in zip(regs, args):
      uc.reg_write(reg, value)
    uc.reg_write(UC_ARM_REG_SP, 0x20008000)
    uc.reg_write(UC_ARM_REG_LR, halt | 1)
    uc.emu_start(symbols[name] | 1, halt)

  print('Engine::Process per 8-sample block (budget %d cycles @ 72 MHz)'
        % CYCLES_PER_BLOCK)
  cases = [
      ('mono, 7 saws, 24 dB, chorus Mid', 0, 0, 2, 0),
      ('5th, 14 saws, 24 dB, chorus Mid', 4, 0, 2, 0),
      ('major, 21 saws, 24 dB, chorus Mid', 1, 0, 2, 0),
      ('major, 21 saws, 12 dB, chorus off', 1, 0, 0, 1),
      ('major, saw+square, 24 dB, chorus Mid', 1, 1, 2, 0),
      ('major, square+square, 24 dB, chorus Mid', 1, 2, 2, 0),
      ('major, raw saws, 24 dB, chorus Mid', 1, 0, 2, 0x10),
      ('major, 24 dB, chorus Mid + hall reverb', 1, 0, 2 | (2 << 4), 0),
      ('major, raw saws, chorus Mid + hall reverb', 1, 0, 2 | (2 << 4), 0x10),
      ('major, sq+sq, chorus Mid + hall reverb', 1, 2, 2 | (2 << 4), 0),
      ('major @ C6, 21 saws, 24 dB, chorus Mid', 1 | (2 << 8), 0, 2, 0),
      ('major @ C7, 21 saws, 24 dB, chorus Mid', 1 | (3 << 8), 0, 2, 0),
      ('major @ C7, saw+square, 24 dB, chorus Mid', 1 | (3 << 8), 1, 2, 0),
  ]

  if profile:
    cases = [c for c in cases if sys.argv[3] in c[0]]
  for label, chord, wave, chorus, filt in cases:
    call('bench_init', chord, wave, chorus, filt)
    for n in range(64):  # let chord crossfades settle, reverb memory clear
      call('bench_block', n)
    stats['insns'] = stats['cycles'] = 0
    per_address.clear()
    blocks = 256
    for n in range(blocks):
      call('bench_block', n)
    insns = stats['insns'] / blocks
    cycles = stats['cycles'] / blocks
    low = cycles / CYCLES_PER_BLOCK * 100
    print('  %-42s %6.0f insns  ~%6.0f cycles  load %4.1f-%4.1f %%'
          % (label, insns, cycles, low, low * 1.3))
    if profile:
      addr2line = objdump.replace('objdump', 'addr2line')
      addrs = sorted(per_address)
      lines = subprocess.run([addr2line, '-e', elf_path] + ['%x' % a for a in addrs],
                             capture_output=True, text=True).stdout.splitlines()
      by_line = {}
      for a, l in zip(addrs, lines):
        key = l.split('/')[-1].split(' ')[0]
        by_line[key] = by_line.get(key, 0) + per_address[a]
      for key, c in sorted(by_line.items(), key=lambda kv: -kv[1])[:int(__import__('os').environ.get('CPU_BENCH_LINES', '40'))]:
        print('    %6.0f cycles/block  %4.1f %%  %s' % (c / blocks, c / blocks / CYCLES_PER_BLOCK * 100, key))


if __name__ == '__main__':
  main()
