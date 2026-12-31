import socket
from pathlib import Path
data=Path("index.html").read_bytes()
for k in range(12):
    sockets=[socket.create_connection(("10.0.0.1",80),3) for _ in range(3)]
    files=[s.makefile('rb') for s in sockets]
    expected=[[] for _ in sockets]
    for j in range(5):
        for i,s in enumerate(sockets):
            a=100*i+j
            hdr=f'Range: bytes={a}-{a+123}\r\n' if (i+j)%2 else ''
            expected[i].append((206,data[a:a+124]) if hdr else (200,data))
            path='/index.html'
            if (i+j+k)%5==0:
                path='/notfound.html'
                expected[i][-1]=(404,b'404 Not Found\n')
            elif i==1:
                path='/dir/index.html'
            req=f'GET {path} HTTP/1.1\r\nHost: 10.0.0.1\r\n{hdr}Connection: {"close" if j==4 else "keep-alive"}\r\n\r\n'.encode()
            s.sendall(req[:15]);s.sendall(req[15:])
    if k%2:
        for s in sockets:s.shutdown(socket.SHUT_WR)
    for j in range(5):
        for i,f in enumerate(files):
            code,body=expected[i][j]
            status=f.readline()
            assert status.startswith(f'HTTP/1.1 {code} '.encode()),(k,j,i,status)
            headers=dict(line.lower().split(b': ',1) for line in iter(f.readline,b'\r\n'))
            assert f.read(int(headers[b'content-length']))==body,(k,j,i)
    for f,s in zip(files,sockets):f.close();s.close()
    print('PASS interleave',k+1,flush=True)
