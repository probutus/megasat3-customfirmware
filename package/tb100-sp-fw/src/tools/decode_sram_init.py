import struct

with open("firmware.bin", "rb") as f:
    rom = f.read()

def lzss_decompress(src_bytes):
    if not src_bytes:
        return bytearray()
    mode = src_bytes[0]
    if mode == 1:
        return bytearray(src_bytes[1:])

    out = bytearray()
    pos = 1
    end = len(src_bytes)
    flags = 0
    bits_left = 0

    while pos < end:
        if bits_left == 0:
            flags = src_bytes[pos] | (src_bytes[pos + 1] << 8)
            pos += 2
            bits_left = 16

        if (flags & 1) == 0:
            out.append(src_bytes[pos])
            pos += 1
        else:
            b0 = src_bytes[pos]
            b1 = src_bytes[pos + 1]
            pos += 2
            length = (b0 & 0x0F) + 1
            offset = b1 + ((b0 & 0xF0) << 4)
            src_idx = len(out) - offset
            for _ in range(length):
                out.append(out[src_idx])
                src_idx += 1

        flags >>= 1
        bits_left -= 1

    return out

off = 0x7AA8
magic = rom[off:off+4]
decomp_fn = struct.unpack_from("<I", rom, off + 4)[0]
print(f"Header: {magic} | Decompressor ptr: 0x{decomp_fn:08X}\n")

off += 8
sram = {}

while off + 8 <= len(rom):
    dst, size = struct.unpack_from("<Ii", rom, off)
    if dst == 0 and size == 0:
        print(f"[0x{off:04X}] End of INI table.")
        break

    if size == 0:
        print(f"[0x{off:04X}] DST=0x{dst:08X} | Skip (size=0)")
        off += 8
    elif size < 0:
        zlen = -size
        print(f"[0x{off:04X}] DST=0x{dst:08X} | memset(0x00, {zlen} bytes -> 0x{dst+zlen-1:08X})")
        for i in range(zlen):
            sram[dst + i] = 0
        off += 8
    else:
        comp_data = rom[off + 8 : off + 8 + size]
        raw = lzss_decompress(comp_data)
        print(f"[0x{off:04X}] DST=0x{dst:08X} | LZSS {size} B -> {len(raw)} B (0x{dst+len(raw)-1:08X})")
        for i, b in enumerate(raw):
            sram[dst + i] = b
        off += 8 + ((size + 3) & ~3)

print("\n--- Decoded Command Table at 0xFFF003C4 (13 entries) ---")
for cmd_id in range(13):
    base = 0xFFF003C4 + cmd_id * 8
    if all((base + i) in sram for i in range(8)):
        blob = bytes(sram[base + i] for i in range(8))
        fn_ptr, exp_arg, rep_len = struct.unpack("<IHH", blob)
        print(f"Cmd {cmd_id:2d}: handler=0x{fn_ptr:08X}, expected_arg=0x{exp_arg:04X}, reply_len=0x{rep_len:04X}")

print("\n--- Hexdump of Initialized Data (0xFFF00304 - 0xFFF00430) ---")
for addr in range(0xFFF00304, 0xFFF00430, 16):
    vals = [sram.get(addr + i, 0) for i in range(16)]
    hex_str = " ".join(f"{b:02x}" for b in vals)
    asc_str = "".join(chr(b) if 32 <= b < 127 else "." for b in vals)
    print(f"0x{addr:08X}: {hex_str}  |{asc_str}|")

