#!/usr/bin/env python3
"""独立校验抓包，统计重发及客户端有效载荷的序号覆盖；重发不重复计数。"""
from pathlib import Path
import struct
import sys
import json

def valid(data):
    data += b'\0'*(len(data)%2)
    total = sum(struct.unpack('!%dH' % (len(data)//2), data))
    while total >> 16:
        total = (total & 65535)+(total >> 16)
    return total == 65535

results = {}
for path in sorted(Path(sys.argv[1]).glob('*/transfer.pcap')):
    seen, intervals = set(), []
    records = retries = payload = 0
    start = None
    with path.open('rb') as f:
        endian = {b'\xd4\xc3\xb2\xa1':'<', b'\xa1\xb2\xc3\xd4':'>'}[f.read(24)[:4]]
        while record := f.read(16):
            frame = f.read(struct.unpack(endian+'IIII', record)[2])
            if frame[12:14] != b'\x08\x00':
                continue
            ip = frame[14:]
            ihl = (ip[0] & 15)*4
            if ip[9] != 6:
                continue
            tcp = ip[ihl:int.from_bytes(ip[2:4], 'big')]
            pseudo = ip[12:20]+b'\0\x06'+struct.pack('!H', len(tcp))
            assert valid(ip[:ihl]) and valid(pseudo+tcp), (path, records)
            records += 1
            sport, dport, seq = struct.unpack('!HHI', tcp[:8])
            size = len(tcp)-(tcp[12] >> 4)*4
            if dport==10001:
                if tcp[13]&2:
                    start = (seq+1)&0xffffffff
                if size:
                    assert start is not None
                    offset = (seq-start)&0xffffffff
                    # 零窗口探测处于已发送序号内，也可能是重复段。
                    if offset < 0x80000000:
                        intervals.append((offset, offset+size))
                    key = (seq, size)
                    retries += key in seen
                    seen.add(key)
                    payload += size
    end = covered = 0
    for left, right in sorted(intervals):
        assert left <= end, (path, 'capture gap', left, end)
        covered += max(0, right-max(left, end))
        end = max(end, right)
    expected = (path.parent/'client/client-input.dat').stat().st_size
    assert covered == expected, (path, covered, expected)
    results[path.parent.name] = dict(records=records, sent_payload_bytes=payload,
        repeated_data_records=retries, unique_payload_bytes=covered, checksums_valid=True)
    print('PASS %s: %d TCP records, %d repeated data records, %d unique payload bytes; checksums valid'
          % (path.parent.name, records, retries, covered))
assert len(results)==3, 'expected all three scenarios'
(Path(sys.argv[1])/'pcap-check.json').write_text(json.dumps(results, indent=2)+'\n')
