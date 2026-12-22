#!/bin/sh
set -e

BINARIES_DIR="$1"
BOARD_DIR="$(dirname "$0")"

python3 - "$BOARD_DIR" "$BINARIES_DIR" << 'PYEOF'
import gzip, os, struct, sys, zlib

board_dir = sys.argv[1]
binaries_dir = sys.argv[2]

hdr = bytearray(open(os.path.join(board_dir, "uimage_header.bin"), "rb").read())
kernel = bytearray(open(os.path.join(board_dir, "kernel_raw.bin"), "rb").read())
new_cpio = open(os.path.join(binaries_dir, "rootfs.cpio"), "rb").read()

start = 0x2000
# Exaktes Ende des urspruenglichen initramfs-Bereichs vor dem Kernel-Code (0x00c2c000):
# Falls nach 0x00c20000 noch Reste des alten cpio liegen, bis 0x00c2c000 mit 0x00 fuellen
# und pruefen, wo im Original-Kernel das alte cpio endete:
end = 0x00c2ac00

slot_size = end - start
print(f"Original initramfs-Bereich: {start:#x} .. {end:#x} ({slot_size} Bytes) | Neues rootfs.cpio: {len(new_cpio)} Bytes")

if len(new_cpio) > slot_size:
    raise RuntimeError(f"rootfs.cpio ({len(new_cpio)} Bytes) ist groesser als der Slot ({slot_size} Bytes)!")

kernel[start:end] = new_cpio + b"\x00" * (slot_size - len(new_cpio))
comp_kernel = gzip.compress(bytes(kernel), compresslevel=9)

struct.pack_into(">I", hdr, 12, len(comp_kernel))
dcrc = zlib.crc32(comp_kernel) & 0xffffffff
struct.pack_into(">I", hdr, 24, dcrc)
hdr[4:8] = b"\x00\x00\x00\x00"
hcrc = zlib.crc32(hdr) & 0xffffffff
struct.pack_into(">I", hdr, 4, hcrc)

out_path = os.path.join(binaries_dir, "uImage")
open(out_path, "wb").write(bytes(hdr) + comp_kernel)
print(f">>> Fertiges Megasat uImage erzeugt: {out_path} ({len(comp_kernel)+64} Bytes)")
PYEOF
