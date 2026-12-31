import os,sys,time,hashlib,subprocess
from pathlib import Path
os.chdir('17-http_tcpstack')
sys.path.insert(0,os.getcwd())
from tcp_topo_loss import TCPTopo,Mininet,OVSBridge,TCLink
net=Mininet(topo=TCPTopo(),switch=OVSBridge,controller=None,link=TCLink)
a,b=net.get('h1','h2')
proc=None
try:
    net.start()
    for host in (a,b):
        host.cmd('ethtool -K '+host.name+'-eth0 tso off gso off gro off tx off rx off')
    for name in ['tcp_rst','arp','icmp','ip_forward']:
        a.cmd('bash scripts/disable_'+name+'.sh')
    env={k:v for k,v in os.environ.items() if not k.lower().endswith('_proxy')}
    proc=a.popen(['../test-results/submission-build/http-server'],stdout=open('../stdout.log','w'),stderr=open('../server.log','w'))
    time.sleep(.6)
    def run(*cmd):
        job=b.popen(list(cmd),env=env,stdout=None,stderr=None)
        assert job.wait(timeout=60)==0
    run('python3','test.py')
    print('PASS original test.py',flush=True)
    run('python3','../interleave.py')
    f=Path('large.dat')
    f.write_bytes(os.urandom(4194304))
    run('wget','-q','-T','15','-t','1','-O','../test-results/received.dat','http://10.0.0.1/large.dat')
    out=Path('../test-results/received.dat')
    subprocess.run(['md5sum',str(f),str(out)],check=True)
    assert f.read_bytes()==out.read_bytes() and proc.poll() is None
    print('PASS wget 4MiB')
finally:
    if proc:
        proc.terminate()
        proc.wait()
    net.stop()
