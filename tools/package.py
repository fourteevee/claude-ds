#!/usr/bin/env python3
"""Turn ClaudeDS.nds into the install package (SD-NAND title KCLE + ClaudeDS.dsi)."""
import os, shutil, sys
here = os.path.dirname(os.path.abspath(__file__)); root = os.path.dirname(here)
sys.path.insert(0, here)
from ntm_fixheader import ntm_install, crc16
from maketmd import make_tmd
import hashlib
app = ntm_install(open(os.path.join(root, 'ClaudeDS.nds'), 'rb').read(), 'KCLE')
pkg = os.path.join(root, 'install-package')
c = os.path.join(pkg, 'title', '00030004', '4b434c45', 'content')
os.makedirs(c, exist_ok=True)
os.makedirs(os.path.join(pkg, '_nds', 'claude'), exist_ok=True)
open(os.path.join(c, '00000000.app'), 'wb').write(app)
open(os.path.join(c, 'title.tmd'), 'wb').write(make_tmd(app))
open(os.path.join(pkg, 'ClaudeDS.dsi'), 'wb').write(app)
shutil.copy(os.path.join(root, 'sdcard', '_nds', 'claude', 'config.ini.example'), os.path.join(pkg, '_nds', 'claude'))
shutil.copytree(os.path.join(root, 'sdcard', '_nds', 'claude', 'music'), os.path.join(pkg, '_nds', 'claude', 'music'), dirs_exist_ok=True)
for f in ('README.md', 'LICENSE', 'THIRD-PARTY.md'):
    shutil.copy(os.path.join(root, f), pkg)
shutil.copytree(os.path.join(root, 'LICENSES'), os.path.join(pkg, 'LICENSES'), dirs_exist_ok=True)
tmd = open(os.path.join(c, 'title.tmd'), 'rb').read()
print('package ok', crc16(app[:0x15E]) == int.from_bytes(app[0x15E:0x160], 'little'),
      tmd[0x1F4:0x208] == hashlib.sha1(app).digest(), len(app), 'bytes')
