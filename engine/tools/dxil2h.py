#!/usr/bin/env python3
"""Embed a DXIL bytecode file in a C header for the native DX12 pass."""
import pathlib
import sys

source = pathlib.Path(sys.argv[1])
output = pathlib.Path(sys.argv[2])
symbol = sys.argv[3]
data = source.read_bytes()
if not data:
    raise SystemExit(f"empty DXIL shader: {source}")

with output.open("w", newline="\n") as f:
    f.write(f"static const unsigned char {symbol}[] = {{\n")
    for i in range(0, len(data), 16):
        f.write("    " + ", ".join(f"0x{byte:02x}" for byte in data[i:i + 16]) + ",\n")
    f.write("};\n")
    f.write(f"static const unsigned int {symbol}_size = {len(data)}u;\n")
