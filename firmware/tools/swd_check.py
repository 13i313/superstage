#!/usr/bin/env python3
"""Read-only check of a Stages or Steps module over an ST-Link. Writes nothing to
the chip: it attaches without a reset and only reads memory.

    swd_check.py            identify the chip and report readout protection
    swd_check.py --backup out.bin   also save the whole 256 KB flash to a file
"""
import sys

from pyocd.core.helpers import ConnectHelper

DBGMCU_IDCODE = 0xE0042000
FLASH_SIZE_REG = 0x1FFFF7CC
FLASH_OBR = 0x4002201C
FLASH_BASE, FLASH_BYTES = 0x08000000, 0x40000
APP_VECTORS = 0x08008000
SETTINGS_BASE = 0x08004000
PARTS = {0x432: "STM32F37x (expected for Stages)"}

session = ConnectHelper.session_with_chosen_probe(
    blocking=False, target_override="cortex_m", connect_mode="attach",
    options={"resume_on_disconnect": True, "frequency": 1000000})
if session is None:
    sys.exit("No ST-Link found. Check its USB cable.")

with session:
    target = session.board.target
    print("probe:", session.probe.description)
    idcode = target.read32(DBGMCU_IDCODE)
    dev = idcode & 0xFFF
    print(f"chip: dev id 0x{dev:03x}, rev 0x{idcode >> 16:04x}: {PARTS.get(dev, 'NOT an STM32F37x')}")
    print("flash size:", target.read16(FLASH_SIZE_REG), "KB (expected 256)")
    rdp = (target.read32(FLASH_OBR) >> 1) & 3
    print("readout protection:", {0: "off", 1: "ON, level 1", 3: "ON, level 1"}.get(rdp, "level 2"))
    if rdp:
        sys.exit("Protection is on. Stop here: removing it erases the chip, calibration included.")

    def is_blank(data):
        return all(b == 0xFF for b in data)

    sp, reset = target.read32(APP_VECTORS), target.read32(APP_VECTORS + 4)
    print(f"bootloader present: {not is_blank(target.read_memory_block8(FLASH_BASE, 64))}")
    print(f"application vectors: SP 0x{sp:08x}, reset 0x{reset:08x}"
          f" ({'looks valid' if sp >> 24 == 0x20 and reset >> 24 == 0x08 else 'unexpected'})")
    print(f"calibration page present: {not is_blank(target.read_memory_block8(SETTINGS_BASE, 256))}")

    if len(sys.argv) == 3 and sys.argv[1] == "--backup":
        data = bytes(target.read_memory_block8(FLASH_BASE, FLASH_BYTES))
        if is_blank(data) or not any(data):
            sys.exit("Read back all blank: the backup is not usable.")
        with open(sys.argv[2], "wb") as f:
            f.write(data)
        print(f"saved {len(data)} bytes to {sys.argv[2]}")
