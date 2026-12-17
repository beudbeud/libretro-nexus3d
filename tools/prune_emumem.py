#!/usr/bin/env python3
"""Keep only the memory-system template instantiations this board uses.

MAME instantiates its address space / handler templates for every data width,
address shift, endianness and dispatch level. The ARM920T has its own direct
bus (arm7bus.h), so only the QS1000s are left on emumem: 8-bit little-endian
spaces at shift 0, with 24 address bits (sample ROM), 16 (8051 program, xdata)
or 8 (8051 sfr, idata). The search tree goes from 24 or 16 down to 14 (see
handler_entry_dispatch_level in emumem.h).

Cutting too far cannot pass silently: a removed instantiation that is still
referenced fails the link under -Wl,--no-undefined, and an address width the
switch no longer covers hits MAME's own "Unhandled address bus width"
fatalerror at machine start.

Usage: tools/prune_emumem.py [<nexus3d/src/emu dir>]  (after tools/extract.py)
"""
import os, re, sys

# (width, address shift) pairs: the 8-bit buses.
HANDLER_PAIRS = {(0, 0)}
SPACE_PAIRS = {(0, 0)}
# Dispatch nodes exist only at these address bits: the root widths, and 14, the
# level below 16 and 24.
DISPATCH_HIGHBITS = {8, 14, 16, 24}
# Address bus widths the devices ask for. The switch in emumem_aspace.cpp names
# one dispatch instantiation per width, so it is cut alongside them.
ROOT_WIDTHS = {8, 16, 24}

EMU = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'nexus3d', 'src', 'emu')
FILES = [f for f in os.listdir(EMU) if f.startswith('emumem') and f.endswith('.cpp')]

ROOT_CASE = re.compile(r'^\s*case\s+(\d+):\s*m_root_read = new handler_entry_read_dispatch<')
# memory_view's own factory names every dispatch width too. No device in this
# subset creates a view, so the switch is dead weight here, but it still has to
# shrink with the instantiations or the link breaks; its default: abort() stays.
VIEW_CASE = re.compile(r'^\s*case\s*(\d+): r = new handler_entry_read_dispatch<')

INST = re.compile(r'template class (\w+)<([^>]*)>')
ASPACE = re.compile(r'memory\.allocate<address_space_specific<([^>]*)>>')
MVIEW = re.compile(r'new memory_view_entry_specific<([^>]*)>')
MVE = re.compile(r'\b\w+_make_\d<([^>]*)>\(')   # mve_make_2<W, S>( and h_make_1<W, S>( factories

def keep(line):
    m = ROOT_CASE.match(line)
    if m:
        return int(m.group(1)) in ROOT_WIDTHS
    m = VIEW_CASE.match(line)
    if m:
        return int(m.group(1)) in DISPATCH_HIGHBITS
    m = INST.search(line) or ASPACE.search(line) or MVIEW.search(line) or MVE.search(line)
    if not m:
        return True
    if m.re is MVE:
        args = [a.strip() for a in m.group(1).split(',')]
        if len(args) != 2:
            return True   # symbolic parameters (mve_make_1<0, Width, AddrShift>)
        try:
            return (int(args[0]), int(args[1])) in SPACE_PAIRS
        except ValueError:
            return True
    args = [a.strip() for a in m.group(m.lastindex).split(',')]
    name = m.group(1) if m.re is INST else ('address_space_specific' if m.re is ASPACE else 'memory_view_entry_specific')
    if name.endswith('_dispatch'):
        try:
            if int(args[0]) not in DISPATCH_HIGHBITS:
                return False
        except ValueError:
            pass
        w, s, allowed = args[1], args[2], SPACE_PAIRS
    elif name in ('address_space_specific', 'memory_view_entry_specific'):
        w, s, allowed = args[1], args[2], SPACE_PAIRS
    else:
        w, s, allowed = args[0], args[1], HANDLER_PAIRS
    try:
        return (int(w), int(s)) in allowed
    except ValueError:
        return True

total_removed = 0
for f in sorted(FILES):
    p = os.path.join(EMU, f)
    lines = open(p).read().split('\n')
    kept = [l for l in lines if keep(l)]
    removed = len(lines) - len(kept)
    if removed:
        open(p, 'w').write('\n'.join(kept))
        print(f'{f}: -{removed} instantiations')
    total_removed += removed
print(f'{total_removed} instantiations removed')
