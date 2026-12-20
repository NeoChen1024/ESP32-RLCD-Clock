#!/usr/bin/env python3
"""Double every pixel of a BDF bitmap font (used for the 64px clock font)."""

import sys


def scale_row(hexrow, width):
    data = bytes.fromhex(hexrow)
    bits = []
    for byte in data:
        for shift in range(7, -1, -1):
            bits.append((byte >> shift) & 1)
    bits = bits[:width]
    out = []
    for bit in bits:
        out.extend((bit, bit))
    out.extend([0] * ((8 - len(out) % 8) % 8))
    result = bytearray()
    for i in range(0, len(out), 8):
        value = 0
        for bit in out[i:i + 8]:
            value = (value << 1) | bit
        result.append(value)
    return result.hex().upper()


def scale_bdf(source, destination):
    lines = open(source, encoding="ascii").read().splitlines()
    out = []
    i = 0
    while i < len(lines):
        line = lines[i]
        if line.startswith(("FONTBOUNDINGBOX ", "FONT_ASCENT ", "FONT_DESCENT ",
                            "PIXEL_SIZE ", "POINT_SIZE ")):
            parts = line.split()
            if line.startswith("FONTBOUNDINGBOX "):
                values = [int(x) * 2 for x in parts[1:]]
            else:
                values = [int(parts[1]) * 2]
            out.append(f"{parts[0]} " + " ".join(map(str, values)))
        elif line.startswith("SIZE "):
            parts = line.split()
            out.append(f"SIZE {int(parts[1]) * 2} {parts[2]} {parts[3]}")
        elif line.startswith("DWIDTH "):
            parts = line.split()
            out.append(f"DWIDTH {int(parts[1]) * 2} {int(parts[2]) * 2}")
        elif line.startswith("BBX "):
            values = [int(x) * 2 for x in line.split()[1:]]
            out.append("BBX " + " ".join(map(str, values)))
        elif line == "BITMAP":
            out.append(line)
            i += 1
            rows = []
            while i < len(lines) and lines[i] != "ENDCHAR":
                rows.append(lines[i].strip())
                i += 1
            width = None
            for previous in reversed(out):
                if previous.startswith("BBX "):
                    width = int(previous.split()[1])
                    break
            if width is None:
                raise ValueError("BITMAP without preceding BBX")
            for row in rows:
                scaled = scale_row(row, width)
                out.append(scaled)
                out.append(scaled)
            continue
        else:
            out.append(line)
        i += 1
    with open(destination, "w", encoding="ascii") as f:
        f.write("\n".join(out) + "\n")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("usage: scale_bdf_2x.py SOURCE.bdf DEST.bdf")
    scale_bdf(sys.argv[1], sys.argv[2])
