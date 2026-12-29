#!/usr/bin/env python3
"""Linux系统TCP文件收发参考端，文件名与OJ约定一致。"""
import socket
import sys

if sys.argv[1] == 'server':
    with socket.socket() as listener:
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind(('0.0.0.0', int(sys.argv[2])))
        listener.listen(3)
        conn, _ = listener.accept()
        with conn, open('server-output.dat', 'wb') as output:
            while data := conn.recv(32768):
                output.write(data)
else:
    with socket.create_connection((sys.argv[2], int(sys.argv[3]))) as conn:
        with open('client-input.dat', 'rb') as source:
            while data := source.read(32768):
                conn.sendall(data)
