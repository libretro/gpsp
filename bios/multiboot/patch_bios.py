#!/usr/bin/env python3
"""Bake the compiled MultiBoot block into ../open_gba_bios.bin."""

import struct
import sys

BIOS_SIZE = 0x4000
BLOCK_ADDR = 0x2440

OFF_LDR_BOOTHOOK = 0x0058
OFF_SWI_SOFTRESET = 0x00B0
OFF_SWI_MULTIBOOT = 0x0144
OFF_BOOTHOOK_LIT = 0x0164

INSN_LDR_LR_BOOTHOOK = 0xE59FE104
ADDR_SWI_SOFTRESET = 0x00001804
ADDR_SWI_INVALID = 0x0000015C


def main():
    if len(sys.argv) != 5:
        sys.exit(
            "usage: patch_bios.py <open_gba_bios.bin> <multiboot.bin> "
            "<swi_MultiBoot_hex> <bios_BootHook_hex>"
        )

    bios_path = sys.argv[1]
    blob_path = sys.argv[2]
    multiboot_addr = int(sys.argv[3], 16)
    boothook_addr = int(sys.argv[4], 16)

    with open(bios_path, "rb") as f:
        bios = bytearray(f.read())
    with open(blob_path, "rb") as f:
        blob = f.read()

    if len(bios) != BIOS_SIZE:
        sys.exit(f"expected {BIOS_SIZE}-byte BIOS, got {len(bios)}")

    ldr_insn = struct.unpack_from("<I", bios, OFF_LDR_BOOTHOOK)[0]
    if ldr_insn != INSN_LDR_LR_BOOTHOOK:
        sys.exit(
            f"unexpected instruction at 0x{OFF_LDR_BOOTHOOK:04X}: "
            f"0x{ldr_insn:08X} (expected 0x{INSN_LDR_LR_BOOTHOOK:08X})"
        )

    softreset_vec = struct.unpack_from("<I", bios, OFF_SWI_SOFTRESET)[0]
    if softreset_vec != ADDR_SWI_SOFTRESET:
        sys.exit(
            f"unexpected vector at 0x{OFF_SWI_SOFTRESET:04X}: "
            f"0x{softreset_vec:08X} (expected 0x{ADDR_SWI_SOFTRESET:08X})"
        )

    cur_mb = struct.unpack_from("<I", bios, OFF_SWI_MULTIBOOT)[0]
    if cur_mb != ADDR_SWI_INVALID and not (BLOCK_ADDR <= cur_mb < BIOS_SIZE):
        sys.exit(
            f"unexpected SWI 25h vector at 0x{OFF_SWI_MULTIBOOT:04X}: "
            f"0x{cur_mb:08X}"
        )

    cur_bh = struct.unpack_from("<I", bios, OFF_BOOTHOOK_LIT)[0]
    if cur_bh != ADDR_SWI_SOFTRESET and not (BLOCK_ADDR <= cur_bh < BIOS_SIZE):
        sys.exit(
            f"unexpected boot literal at 0x{OFF_BOOTHOOK_LIT:04X}: "
            f"0x{cur_bh:08X}"
        )

    if len(blob) == 0 or BLOCK_ADDR + len(blob) > BIOS_SIZE:
        sys.exit(
            f"MultiBoot block ({len(blob)} bytes) does not fit in "
            f"0x{BLOCK_ADDR:04X}..0x{BIOS_SIZE:04X}"
        )

    for name, addr in (("swi_MultiBoot", multiboot_addr), ("bios_BootHook", boothook_addr)):
        if not (BLOCK_ADDR <= addr < BLOCK_ADDR + len(blob)) or (addr & 3) != 0:
            sys.exit(f"invalid {name} address: 0x{addr:08X}")

    bios[BLOCK_ADDR:BIOS_SIZE] = b"\x00" * (BIOS_SIZE - BLOCK_ADDR)
    bios[BLOCK_ADDR:BLOCK_ADDR + len(blob)] = blob
    struct.pack_into("<I", bios, OFF_SWI_MULTIBOOT, multiboot_addr)
    struct.pack_into("<I", bios, OFF_BOOTHOOK_LIT, boothook_addr)

    with open(bios_path, "wb") as f:
        f.write(bios)

    print(
        f"Patched {bios_path}: {len(blob)} bytes at 0x{BLOCK_ADDR:04X}, "
        f"swi_MultiBoot=0x{multiboot_addr:04X}, bios_BootHook=0x{boothook_addr:04X}"
    )


if __name__ == "__main__":
    main()
