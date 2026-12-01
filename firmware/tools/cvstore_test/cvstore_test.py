# Runs LoadCvAmounts / SaveCvAmountsIfNeeded from the real stages.elf in
# Unicorn against a NOR-flash model (FLASH_* driver calls intercepted).
# Usage: python cvstore_test.py stages.elf [flash_kb]
import random
import struct
import sys

from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_CODE
from unicorn.arm_const import (UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_SP,
                               UC_ARM_REG_LR, UC_ARM_REG_PC, UC_CPU_ARM_CORTEX_M4)

MAGIC = 0x53534341
KB = int(sys.argv[2]) if len(sys.argv) > 2 else 256
END = 0x08000000 + KB * 1024
STORE, ERASE = END - 0x400, (END - 0x400) & ~0x7FF

path = sys.argv[1]
uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
uc.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_M4)
uc.mem_map(0x08000000, max(0x40000, KB * 1024))
uc.mem_map(0x20000000, 0x10000)
uc.mem_map(0xE000E000, 0x1000)
uc.mem_map(0x1FFFF000, 0x1000)
uc.mem_write(0xE000ED88, (0xF << 20).to_bytes(4, 'little'))
sym = {}
segments = []
with open(path, 'rb') as f:
  elf = ELFFile(f)
  for s in elf.iter_segments():
    if s['p_type'] == 'PT_LOAD' and s['p_filesz']:
      segments.append((s['p_vaddr'], s.data()))
      # .data load image lives in flash too
      uc.mem_write(s['p_paddr'], s.data())
      uc.mem_write(s['p_vaddr'], s.data())
  for s in elf.get_section_by_name('.symtab').iter_symbols():
    sym[s.name] = s['st_value']
halt = 0x08000100  # unused bootloader area, only a return target
log = {'erase': 0, 'prog': 0, 'violations': 0, 'locked': True}


def ret(uc):
  uc.reg_write(UC_ARM_REG_R0, 4)  # FLASH_COMPLETE
  uc.reg_write(UC_ARM_REG_PC, uc.reg_read(UC_ARM_REG_LR))


def hook(uc, addr, size, _):
  if addr == sym['FLASH_Unlock'] & ~1:
    log['locked'] = False; ret(uc)
  elif addr == sym['FLASH_Lock'] & ~1:
    log['locked'] = True; ret(uc)
  elif addr == sym['FLASH_ErasePage'] & ~1:
    a = uc.reg_read(UC_ARM_REG_R0) & ~0x7FF
    assert not log['locked'], 'erase while locked'
    assert a >= ERASE, 'erase outside the store: %08x' % a
    uc.mem_write(a, b'\xff' * 0x800)
    log['erase'] += 1; ret(uc)
  elif addr == sym['FLASH_ProgramWord'] & ~1:
    a, v = uc.reg_read(UC_ARM_REG_R0), uc.reg_read(UC_ARM_REG_R1)
    assert not log['locked'], 'program while locked'
    assert STORE <= a < END, 'program outside the store: %08x' % a
    old = struct.unpack('<I', uc.mem_read(a, 4))[0]
    if old != 0xFFFFFFFF:
      log['violations'] += 1
    uc.mem_write(a, struct.pack('<I', old & v))
    log['prog'] += 1; ret(uc)


uc.hook_add(UC_HOOK_CODE, hook)


def call(name):
  uc.reg_write(UC_ARM_REG_SP, 0x20008000)
  uc.reg_write(UC_ARM_REG_LR, halt | 1)
  uc.emu_start(sym[name] | 1, halt, count=2_000_000)


def boot(flash_kb=KB):
  # Power-cycle: RAM back to its load image and zeroed .bss, flash kept.
  uc.mem_write(0x20000000, b'\x00' * 0x10000)
  for vaddr, data in segments:
    if vaddr >= 0x20000000:
      uc.mem_write(vaddr, data)
  uc.mem_write(0x1FFFF7CC, struct.pack('<H', flash_kb))
  call('_Z13LoadCvAmountsv')


def u8(name, n):
  return list(uc.mem_read(sym[name], n))


def u32(name):
  return struct.unpack('<I', uc.mem_read(sym[name], 4))[0]


def save(vals):
  uc.mem_write(sym['cv_pending'], bytes([0] + vals))
  uc.mem_write(sym['cv_save_pending'], b'\x01')
  call('_Z21SaveCvAmountsIfNeededv')


ok = True
def check(cond, msg):
  global ok
  print(('ok:   ' if cond else 'FAIL: ') + msg)
  ok = ok and cond

# 1. Blank store: defaults, store enabled, next slot at the start.
uc.mem_write(ERASE, b'\xff' * 0x800)
boot()
check(u8('cv_store_enabled', 1) == [1] and u32('cv_store_next') == STORE and
      u8('cv_saved', 6)[1:] == [255] * 5, 'blank store: enabled, amounts full, next %08x' % u32('cv_store_next'))

# 2. One save, then a power cycle reads it back.
save([128, 0, 200, 255, 17])
boot()
check(u8('cv_saved', 6)[1:] == [128, 0, 200, 255, 17] and u32('cv_store_next') == STORE + 16,
      'save + power cycle: %s, next %08x' % (u8('cv_saved', 6)[1:], u32('cv_store_next')))

# 3. Saving the same values again writes nothing.
p = log['prog']; save([128, 0, 200, 255, 17])
check(log['prog'] == p, 'unchanged amounts are not rewritten')

# 4. 150 saves: wraps (erases) and always reads back the latest.
random.seed(3); last = None; good = True
for i in range(150):
  last = [random.randrange(256) for _ in range(5)]
  save(last)
  if i % 37 == 0:
    boot(); good = good and u8('cv_saved', 6)[1:] == last
boot()
check(good and u8('cv_saved', 6)[1:] == last and log['erase'] >= 4 and log['violations'] == 0,
      '150 saves: latest read back, %d erases, %d overwrite violations' % (log['erase'], log['violations']))

# 5. Torn write: magic programmed but the rest not (power cut) -> skipped.
nxt = u32('cv_store_next')
if nxt + 16 > END:
  save([1, 2, 3, 4, 5]); boot(); nxt = u32('cv_store_next')
good_vals = u8('cv_saved', 6)[1:]
uc.mem_write(nxt, struct.pack('<I', MAGIC))
boot()
check(u8('cv_saved', 6)[1:] == good_vals and u32('cv_store_next') == nxt + 16,
      'torn record skipped, previous values kept, next after it')
save([9, 9, 9, 9, 9]); boot()
check(u8('cv_saved', 6)[1:] == [9] * 5, 'saving after a torn record works')

# 6. Garbage in the store page (e.g. another firmware's code): no crash,
# defaults, first save erases and works.
random.seed(5)
uc.mem_write(ERASE, bytes(random.randrange(256) for _ in range(0x800)))
boot()
check(u8('cv_saved', 6)[1:] == [255] * 5, 'garbage page: defaults (%s)' % u8('cv_saved', 6)[1:])
e = log['erase']; save([10, 20, 30, 40, 50]); boot()
check(u8('cv_saved', 6)[1:] == [10, 20, 30, 40, 50] and log['erase'] > e, 'garbage page: first save erases, then reads back')

# 7. A chip too small for the image below the store: store off, nothing
# read or written.
p, e = log['prog'], log['erase']
boot(64)
check(u8('cv_store_enabled', 1) == [0] and u8('cv_saved', 6)[1:] == [255] * 5, '64 KB chip: store disabled, defaults')
save([1, 1, 1, 1, 1])
check(log['prog'] == p and log['erase'] == e, '64 KB chip: save writes nothing')

print(('ALL PASSED' if ok else 'FAILURES') + ' (%d KB flash, store at %08x)' % (KB, STORE))
