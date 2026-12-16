#!/usr/bin/env python3
"""Disassemble ARM code from a main RAM dump (N3D_DUMP=<frame>:<file>).

Usage: tools/dasm.py <ram.bin> <addr> [bytes=0x100]
       tools/dasm.py <ram.bin> str <addr>     print the C string at addr

Addresses are hex. Needs MAME's unidasm on the PATH.
"""
import os, subprocess, sys, tempfile

ram = open(sys.argv[1], 'rb').read()
if sys.argv[2] == 'str':
    a = int(sys.argv[3], 16)
    print(repr(ram[a:ram.index(b'\0', a)].decode('latin1')))
    sys.exit(0)
addr = int(sys.argv[2], 16)
size = int(sys.argv[3], 16) if len(sys.argv) > 3 else 0x100
with tempfile.NamedTemporaryFile(suffix='.bin', delete=False) as f:
    f.write(ram[addr:addr + size])
try:
    subprocess.run(['unidasm', f.name, '-arch', 'arm7', '-basepc', '%x' % addr], check=True)
finally:
    os.unlink(f.name)
