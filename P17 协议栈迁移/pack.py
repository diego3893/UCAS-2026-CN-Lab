#!/usr/bin/env python3
"""仅打包可编译C源码、头文件与原Makefile，并独立解压供编译核对。"""
from pathlib import Path
import zipfile
import hashlib
ROOT = Path(__file__).resolve().parent
source = ROOT/'17-http_tcpstack'
files = sorted(list(source.glob('*.c'))+list((source/'include').glob('*.h'))+[source/'Makefile'])
archive = ROOT/'P17-http-server-v2.zip'
with zipfile.ZipFile(archive, 'w', compression=zipfile.ZIP_DEFLATED) as z:
    for path in files:
        z.write(path, path.relative_to(source).as_posix())
assert archive.stat().st_size < 5*1024*1024
with zipfile.ZipFile(archive) as z:
    assert 'Makefile' in z.namelist()
    for path in files:
        assert z.read(path.relative_to(source).as_posix())==path.read_bytes()
    z.extractall(ROOT/'test-results/submission-build')
print('%s: %d files, %d bytes, SHA256=%s' % (archive.name, len(files), archive.stat().st_size,
    hashlib.sha256(archive.read_bytes()).hexdigest()))
