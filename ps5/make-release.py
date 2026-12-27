#!/usr/bin/env python3
"""make-release.py <version>: packs build/ps5-public's app and INSTALL.txt into build/release, with a checksum."""
import hashlib
import os
import sys
import zipfile

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
app, folder = root + '/build/ps5-public/dist/PPSA58410', root + '/build/release'
os.makedirs(folder, exist_ok=True)
name = f'E4-PS5-{sys.argv[1]}.zip'
allowed = {'eboot.bin', 'music', 'notices', 'sce_module', 'sce_sys'}
extra = set(os.listdir(app)) - allowed
if extra:
    sys.exit(f'not packed, the app folder has more than it should: {sorted(extra)}')
with zipfile.ZipFile(f'{folder}/{name}', 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as z:
    z.write(root + '/ps5/INSTALL.txt', 'INSTALL.txt')
    for where, _, files in os.walk(app):
        for f in sorted(files):
            path = os.path.join(where, f)
            z.write(path, 'PPSA58410/' + os.path.relpath(path, app))
with zipfile.ZipFile(f'{folder}/{name}') as z:
    if z.testzip():
        sys.exit('the zip is damaged')
    print(len(z.namelist()), 'files')
digest = hashlib.sha256(open(f'{folder}/{name}', 'rb').read()).hexdigest()
open(f'{folder}/SHA256SUMS', 'w').write(f'{digest}  {name}\n')
print(digest, name)
