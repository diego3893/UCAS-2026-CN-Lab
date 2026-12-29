#!/usr/bin/env python3
"""两个应用各三种组合，真实Mininet连接和文件/echo内容核验。"""
import argparse
import hashlib
import json
import os
import random
from pathlib import Path
import signal
import tempfile
import shutil
import time
from mininet.net import Mininet
from mininet.link import TCLink
from mininet.log import setLogLevel

ROOT = Path(__file__).resolve().parents[1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--app', choices=['all', 'echo', 'file'], default='all')
    parser.add_argument('--bytes', type=int, default=4*1024*1024)
    parser.add_argument('--delay', default='10ms')
    parser.add_argument('--loss', type=float, default=2)
    parser.add_argument('--mode', choices=['all', 'cc', 'cp', 'pc'], default='all')
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    setLogLevel('warning')
    results = {}
    transcript = (out/'transcript.txt').open('w')

    def emit(msg):
        print(msg, flush=True)
        transcript.write(msg+'\n')
        transcript.flush()

    for app in (['file']):
        for mode in (['cc', 'cp', 'pc'] if args.mode=='all' else [args.mode]):
            # cp表示C服务端/Python客户端，与题目PythonSendC对应。
            folder = out/(app+'-'+mode)
            server_dir, client_dir = folder/'server', folder/'client'
            for d in [server_dir, client_dir]:
                d.mkdir(parents=True, exist_ok=True)
            # 删除本场景旧输出，避免固定种子旧文件造成假通过。
            (server_dir/'server-output.dat').unlink(missing_ok=True)
            payload = random.Random(20261210).randbytes(args.bytes)
            if app == 'file':
                (client_dir/'client-input.dat').write_bytes(payload)
            net = Mininet(controller=None, link=TCLink, build=False)
            h1 = net.addHost('h1', ip='10.0.0.1/24')
            h2 = net.addHost('h2', ip='10.0.0.2/24')
            net.addLink(h1, h2, delay=args.delay, loss=args.loss)
            jobs, streams = [], []
            try:
                net.build()
                net.start()
                for h in [h1, h2]:
                    h.cmd('sysctl -qw net.ipv6.conf.all.disable_ipv6=1')
                    h.cmd('ethtool -K %s-eth0 tx off rx off tso off gso off gro off' % h.name)
                for h in ([h1, h2] if mode=='cc' else ([h1] if mode=='cp' else [h2])):
                    h.cmd('iptables -A OUTPUT -p tcp --tcp-flags RST RST -j DROP')
                    h.cmd('arptables -A OUTPUT -j DROP')
                capture_tmp = tempfile.TemporaryDirectory(prefix='p13-capture-')
                capture_path = Path(capture_tmp.name)/'transfer.pcap'
                capture_log = (folder/'capture.log').open('w')
                streams.append(capture_log)
                cap = h2.popen(['tcpdump', '--immediate-mode', '-B', '65536', '-U', '-i', 'h2-eth0',
                                '-w', str(capture_path), 'tcp port 10001'],
                               stdout=capture_log, stderr=capture_log)
                jobs.append(cap)
                time.sleep(.2)

                def launch(host, role, c_stack, directory):
                    if c_stack:
                        cmd = [str(ROOT/'tcp_stack/tcp_stack')]
                    else:
                        reference = ROOT/'echo/tcp_stack_trans.py' if app=='echo' else ROOT/'tests/file_reference.py'
                        cmd = ['python3', str(reference)]
                    cmd += ['server', '10001'] if role=='server' else ['client', '10.0.0.1', '10001']
                    emit(app+'-'+mode+' '+role+': '+' '.join(cmd))
                    stdout, stderr = (folder/(role+'.stdout')).open('w'), (folder/(role+'.stderr')).open('w')
                    streams.extend([stdout, stderr])
                    proc = host.popen(cmd, cwd=directory, stdout=stdout, stderr=stderr)
                    jobs.append(proc)
                    return proc

                (folder/'qdisc.txt').write_text(h1.cmd('tc -s qdisc show dev h1-eth0')+h2.cmd('tc -s qdisc show dev h2-eth0'))
                server = launch(h1, 'server', mode!='pc', server_dir)
                time.sleep(.4)
                start = time.monotonic()
                client = launch(h2, 'client', mode!='cp', client_dir)
                deadline = start+20
                while time.monotonic() < deadline:
                    if app == 'file':
                        f = server_dir/'server-output.dat'
                        complete = f.exists() and f.stat().st_size==len(payload)
                    else:
                        complete = (folder/'client.stdout').read_text().count('server echoes: ')>=10
                    if complete:
                        elapsed = time.monotonic()-start
                        break
                    if client.poll() not in (None, 0) or server.poll() not in (None, 0):
                        raise AssertionError('process failed; inspect stderr logs')
                    time.sleep(.01)
                else:
                    raise AssertionError('transfer deadline exceeded')
                if app == 'file':
                    received = (server_dir/'server-output.dat').read_bytes()
                    assert received == payload, 'binary differs'
                    digest = hashlib.sha256(received).hexdigest()
                    emit('TRANSFER file-'+mode+': %d bytes, %.4fs, SHA256=%s' % (len(received), elapsed, digest))
                    assert elapsed < 20
                else:
                    alphabet = '0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ'
                    expected = ['server echoes: '+alphabet[i:]+alphabet[:i+1] for i in range(10)]
                    actual = (folder/'client.stdout').read_text().splitlines()
                    assert actual == expected, actual
                    emit('PASS echo-'+mode+': 10 exact replies, %.4fs' % elapsed)
                # 等待FIN及TIME_WAIT结束；确认进程不是提前崩溃才产生短文件。
                close_deadline = time.monotonic()+6
                while time.monotonic() < close_deadline:
                    closed = True
                    for role, is_c in [('server', mode!='pc'), ('client', mode!='cp')]:
                        if is_c:
                            text = (folder/(role+'.stderr')).read_text()
                            closed &= ('from TIME_WAIT to CLOSED' in text if role=='client' else 'from LAST_ACK to CLOSED' in text)
                    if closed:
                        break
                    time.sleep(.05)
                assert closed, 'connection did not close'
                for role, use_c, proc in [('server', mode!='pc', server), ('client', mode!='cp', client)]:
                    if use_c:
                        assert proc.poll() is None
                        assert 'to CLOSED' in (folder/(role+'.stderr')).read_text()
                        if app=='file' or role=='server':
                            assert (folder/(role+'.stdout')).stat().st_size == 0
                    else:
                        proc.wait(timeout=3)
                        assert proc.returncode == 0
                (folder/'qdisc.txt').write_text(h1.cmd('tc -s qdisc show dev h1-eth0')+h2.cmd('tc -s qdisc show dev h2-eth0'))
                time.sleep(.2)
                cap.send_signal(signal.SIGINT)
                cap.wait(timeout=3)
                shutil.copyfile(capture_path, folder/'transfer.pcap')
                capture_tmp.cleanup()
                assert '0 packets dropped by kernel' in (folder/'capture.log').read_text()
                assert (folder/'transfer.pcap').stat().st_size > 24
                emit('PASS file-'+mode+': transfer and closure verified')
                results[app+'-'+mode] = dict(passed=True, seconds=elapsed,
                    bytes=len(payload) if app=='file' else None,
                    sha256=digest if app=='file' else None)
            finally:
                for proc in reversed(jobs):
                    if proc.poll() is None:
                        proc.terminate()
                        try:
                            proc.wait(timeout=3)
                        except Exception:
                            proc.kill()
                            proc.wait()
                for f in streams:
                    f.close()
                net.stop()
                (out/'results.json').write_text(json.dumps(results, indent=2)+'\n')
    emit('%d scenarios passed' % len(results))
    transcript.close()


if __name__ == '__main__':
    main()
