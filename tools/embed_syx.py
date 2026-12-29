#!/usr/bin/env python3
"""Embed a SysEx file as a C header (byte array), e.g. for sketches.

Usage: python3 embed_syx.py <file.syx> <HeaderName> <out.h>
"""

import sys


def main() -> int:
    if len(sys.argv) != 4:
        print(__doc__)
        return 1

    src, name, dst = sys.argv[1], sys.argv[2], sys.argv[3]
    with open(src, "rb") as f:
        data = f.read()

    with open(dst, "w") as f:
        f.write("/* auto-generated from %s - do not edit */\n" % src)
        f.write("#pragma once\n\n")
        f.write("#include <stdint.h>\n\n")
        f.write("static const uint16_t %s_len = %d;\n" % (name, len(data)))
        f.write("static const uint8_t %s[%d] = {\n" % (name, len(data)))
        for i in range(0, len(data), 16):
            row = ", ".join("0x%02x" % b for b in data[i:i + 16])
            f.write("    %s,\n" % row)
        f.write("};\n")

    print("%s: %d bytes -> %s (%s)" % (src, len(data), dst, name))
    return 0


if __name__ == "__main__":
    sys.exit(main())
