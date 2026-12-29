#!/usr/bin/env python3
"""Embed one packed voice (or a list of them) as a C header.

Usage: python3 embed_voices.py <file.syx> <HeaderName> <out.h> [voice...]
       voice... = 0-based indices into the bank; default: all 32
"""

import sys


def find_bank_message(data: bytes) -> int:
    for i in range(len(data) - 4104 + 1):
        if (data[i] == 0xF0 and data[i + 1] == 0x43
                and (data[i + 3] & 0x7F) == 0x09
                and ((data[i + 4] << 7) | data[i + 5]) == 4096):
            return i
    raise SystemExit("no 32 voice DX7 bank bulk dump found")


def main() -> int:
    if len(sys.argv) < 4:
        print(__doc__)
        return 1

    src, name, dst = sys.argv[1], sys.argv[2], sys.argv[3]
    with open(src, "rb") as f:
        data = f.read()

    off = find_bank_message(data)
    voices = [int(a) for a in sys.argv[4:]] if len(sys.argv) > 4 else range(32)

    with open(dst, "w") as f:
        f.write("/* auto-generated from %s (bank at offset %d) - do not edit */\n"
                % (src, off))
        f.write("#pragma once\n\n")
        f.write("#include <stdint.h>\n\n")
        f.write("#define %s_COUNT %d\n" % (name.upper(), len(list(voices))))
        f.write("#define %s_VOICE_SIZE 128\n" % name.upper())
        for v in voices:
            packed = data[off + 6 + v * 128: off + 6 + (v + 1) * 128]
            fname = packed[118:128].decode("latin1").rstrip()
            f.write("/* voice %d: \"%s\" */\n" % (v, fname))
            f.write("static const uint8_t %s_%d[128] = {\n" % (name, v))
            for i in range(0, 128, 16):
                row = ", ".join("0x%02x" % b for b in packed[i:i + 16])
                f.write("    %s,\n" % row)
            f.write("};\n\n")

    print("%s: %d voices -> %s (%s)" % (src, len(list(voices)), dst, name))
    return 0


if __name__ == "__main__":
    sys.exit(main())
