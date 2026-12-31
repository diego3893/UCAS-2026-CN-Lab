import requests
from os.path import dirname, realpath

requests.packages.urllib3.disable_warnings()

test_dir = dirname(realpath(__file__))
server_ip = '10.0.0.1'
timeout = 2 # 2 seconds
# proxies = {} to ingore system proxy setting
params = { 'timeout': timeout, 'proxies': {} }

def read_html():
    return open(test_dir + '/index.html', 'rb').read()

# http 200 OK
r = requests.get(f'http://{server_ip}/index.html', **params)
assert(r.status_code == 200 and read_html() == r.content)

# http 404
r = requests.get(f'http://{server_ip}/notfound.html', **params)
assert(r.status_code == 404)

# file in directory
r = requests.get(f'http://{server_ip}/dir/index.html', **params)
assert(r.status_code == 200 and read_html() == r.content)

# http 206
headers = { 'Range': 'bytes=100-200' }
r = requests.get(f'http://{server_ip}/index.html', headers=headers, **params)
assert(r.status_code == 206 and read_html()[100:201] == r.content)

# http 206
headers = { 'Range': 'bytes=100-' }
r = requests.get(f'http://{server_ip}/index.html', headers=headers, **params)
assert(r.status_code == 206 and read_html()[100:] == r.content)
