#!/usr/bin/env python3
"""Extract the Nexus 3D (Interpark / MagicEyes VRENDER 3D) subset of a stock MAME tree into nexus3d/src.

Usage: tools/extract.py <mame-root>

MAME sources are copied verbatim. The device set is computed by include
closure from the driver (every header reached also brings its sibling .cpp),
seeded with the file lists MAME's own scripts/src/cpu.lua uses for the CPUs.
Generated files (driver list, layouts, UI fonts) are produced with MAME's own
build scripts. Files kept in the tree (emu/http.h stand-in, src/recalbox/)
are never overwritten.
"""
import os, re, shutil, subprocess, sys, glob

MAME = os.path.abspath(sys.argv[1])
HERE = os.path.dirname(os.path.abspath(__file__))
DST = os.path.join(HERE, '..', 'nexus3d', 'src')
SRC = os.path.join(MAME, 'src')
DRIVER = 'mame/misc/nexus3d.cpp'

INC_RE = re.compile(r'^\s*#\s*include\s+"([^"]+)"', re.M)
ROOTS = ['emu', 'devices', 'mame', 'mame/shared', 'lib/util', 'lib', 'osd', 'osd/modules', 'frontend/mame']
EXT_SRC = ('.cpp', '.c', '.h', '.hpp', '.ipp', '.hxx', '.inc', '.lst')

# Replaced by libretro stand-ins kept in the tree (see nexus3d/src/emu/http.h).
STUBBED = {'emu/http.h', 'emu/http.cpp', 'emu/drivers/testcpu.cpp'}   # testcpu drags PowerPC and the UML recompiler in
# Removed from the tree and not to come back: the ARM's UML recompiler (arm7sljit.cpp replaces it, the
# ARM reaches its memory through arm7bus.h, not emumem).
DROPPED = {'devices/cpu/arm7/arm7drc.hxx', 'devices/cpu/arm7/arm7tdrc.hxx'}

def cp(rel):
    """Copy one src-relative file, return True when new."""
    if rel in STUBBED or rel in DROPPED or not os.path.isfile(os.path.join(SRC, rel)):
        return False
    dst = os.path.join(DST, rel)
    if os.path.exists(dst):
        return False
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(os.path.join(SRC, rel), dst)
    return True

def cp_dir(rel, exts=EXT_SRC, recursive=True):
    base = os.path.join(SRC, rel)
    for root, dirs, files in os.walk(base):
        for f in files:
            if f.endswith(exts):
                cp(os.path.relpath(os.path.join(root, f), SRC))
        if not recursive:
            break

# ---- seeds ------------------------------------------------------------------
cp_dir('emu')
cp_dir('lib/util')
cp_dir('osd', recursive=False)
cp_dir('osd/interface')
cp_dir('osd/modules/lib')
for f in glob.glob(os.path.join(SRC, 'osd/modules/file/posix*')):
    cp(os.path.relpath(f, SRC))
cp(DRIVER)
# ARM920T: the ARM7 core (scripts/src/cpu.lua list, without the SoCs nothing here uses).
for f in ['arm7.cpp', 'arm7.h', 'arm7thmb.cpp', 'arm7ops.cpp', 'arm7core.h', 'arm7core.hxx', 'arm7drc.hxx',
          'arm7help.h', 'arm7tdrc.hxx', 'cecalls.hxx', 'arm7dasm.cpp', 'arm7dasm.h']:
    cp('devices/cpu/arm7/' + f)
# The board's QDSP QS1000 (one of the two is emulated); the NVRAM that
# backs the I2C settings EEPROM.
for f in ['sound/qs1000', 'machine/nvram']:
    for e in ('.cpp', '.h'):
        cp('devices/' + f + e)
# The QS1000's 8051: its opcode handlers are a .cpp no header includes.
cp('devices/cpu/mcs51/mcs51ops.cpp')
cp('frontend/mame/ui/menuitem.h')   # ui::menu_item, returned by osd_interface::get_slider_list

# ---- include closure --------------------------------------------------------
def resolve(inc, from_rel):
    cands = [os.path.join(os.path.dirname(from_rel), inc)] + [os.path.join(r, inc) for r in ROOTS]
    for c in cands:
        c = os.path.normpath(c)
        if os.path.isfile(os.path.join(SRC, c)):
            return c
    return None

seen = set()
while True:
    added = 0
    for root, dirs, files in os.walk(DST):
        for f in files:
            p = os.path.join(root, f)
            rel = os.path.relpath(p, DST)
            if rel in seen or not f.endswith(EXT_SRC):
                continue
            seen.add(rel)
            try:
                text = open(p, encoding='utf-8', errors='replace').read()
            except OSError:
                continue
            for inc in INC_RE.findall(text):
                r = resolve(inc, rel)
                if r is None:
                    continue
                if cp(r):
                    added += 1
                stem, ext = os.path.splitext(r)
                if ext in ('.h', '.hpp') and os.path.isfile(os.path.join(SRC, stem + '.cpp')):
                    if cp(stem + '.cpp'):
                        added += 1
    if added == 0:
        break

# ---- 3rdparty ---------------------------------------------------------------
def cp3(rel):
    s = os.path.join(MAME, '3rdparty', rel)
    d = os.path.join(DST, '3rdparty', rel)
    if os.path.isdir(s):
        shutil.copytree(s, d, dirs_exist_ok=True)
    else:
        os.makedirs(os.path.dirname(d), exist_ok=True)
        shutil.copy2(s, d)

for rel in ['expat/lib', 'lzma/C', 'flac/include', 'flac/src/libFLAC', 'softfloat3/source', 'softfloat3/build/MAME', 'softfloat3/bochs_ext',
            'nanosvg/src', 'rapidjson/include', 'pugixml/src', 'aes256cbc', 'libjpeg']:
    cp3(rel)
for f in glob.glob(os.path.join(MAME, '3rdparty/utf8proc/utf8proc*')):
    cp3(os.path.relpath(f, os.path.join(MAME, '3rdparty')))
for f in glob.glob(os.path.join(MAME, '3rdparty/expat/*.h')):
    cp3(os.path.relpath(f, os.path.join(MAME, '3rdparty')))

# ---- generated --------------------------------------------------------------
GEN = os.path.join(DST, 'generated')
py = sys.executable
def run(*a, **kw):
    subprocess.run(a, check=True, cwd=MAME, **kw)

os.makedirs(os.path.join(GEN, 'mame'), exist_ok=True)
lst = os.path.join(GEN, 'mame', 'nexus3d.lst')
with open(lst, 'w') as fh:
    fh.write('@source:misc/nexus3d.cpp\n')
    for g in re.findall(r'^GAME\(\s*\d+,\s*(\w+)', open(os.path.join(SRC, DRIVER)).read(), re.M):
        fh.write(g + '\n')
with open(os.path.join(GEN, 'mame', 'drivlist.cpp'), 'w') as out:
    run(py, 'scripts/build/makedep.py', '-r', MAME, 'driverlist', lst, stdout=out)

for lay in glob.glob(os.path.join(SRC, 'emu/layout/*.lay')):
    name = os.path.splitext(os.path.basename(lay))[0]
    os.makedirs(os.path.join(GEN, 'emu/layout'), exist_ok=True)
    run(py, 'scripts/build/complay.py', lay, os.path.join(GEN, 'emu/layout', name + '.lh'), 'layout_' + name)

os.makedirs(os.path.join(GEN, 'emu/ui'), exist_ok=True)
run(py, 'scripts/build/file2str.py', 'scripts/font/NotoSans-Bold.bdc', os.path.join(GEN, 'emu/uismall.fh'), 'font_uismall', 'uint8_t')
bdc = os.path.join(GEN, 'tmp.bdc')
run(py, 'scripts/build/png2bdc.py', 'src/frontend/mame/ui/uicmd14.png', bdc)
run(py, 'scripts/build/file2str.py', bdc, os.path.join(GEN, 'emu/ui/uicmd14.fh'), 'font_uicmd14', 'uint8_t')
os.remove(bdc)

n = sum(len(f) for _, _, f in os.walk(DST))
print(f'{n} files in {os.path.relpath(DST)}')
