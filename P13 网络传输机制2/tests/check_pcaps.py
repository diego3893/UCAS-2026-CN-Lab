#!/usr/bin/env python3
"""独立按网络字节序校验真实抓包，不调用C实现的校验和。"""
from pathlib import Path
import struct
import sys


def valid(data):
    data += b'\0'*(len(data)%2)
    total = sum(struct.unpack('!%dH' % (len(data)//2), data))
    while total >> 16:
        total = (total & 65535)+(total >> 16)
    return total == 65535


for path in sorted(Path(sys.argv[1]).glob('*/transfer.pcap')):
    count, zeros, payload_bytes = 0, 0, 0
    with path.open('rb') as f:
        endian = {b'\xd4\xc3\xb2\xa1': '<', b'\xa1\xb2\xc3\xd4': '>'}[f.read(24)[:4]]
        while record := f.read(16):
            size = struct.unpack(endian+'IIII', record)[2]
            frame = f.read(size)
            if frame[12:14] != b'\x08\x00':
                continue
            ip = frame[14:]
            ihl = (ip[0] & 15)*4
            if ip[9] != 6:
                continue
            tcp = ip[ihl:int.from_bytes(ip[2:4], 'big')]
            pseudo = ip[12:20]+b'\0\x06'+struct.pack('!H', len(tcp))
            assert valid(ip[:ihl]) and valid(pseudo+tcp), (str(path), count)
            count += 1
            zeros += tcp[14:16] == b'\0\0'
            payload_bytes += len(tcp)-(tcp[12] >> 4)*4
    print('PASS %s: %d TCP records, %d payload bytes, %d zero-window advertisements; checksums valid'
          % (path.parent.name, count, payload_bytes, zeros))
