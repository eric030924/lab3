#!/usr/bin/env python3
"""Black-box tests using real executables and sockets."""
import base64
import collections
import contextlib
import http.client
import os
from pathlib import Path
import re
import socket
import subprocess
import time

ROOT = Path(__file__).resolve().parents[1]
os.chdir(ROOT)
EVIDENCE = ROOT / 'evidence'
EVIDENCE.mkdir(exist_ok=True)
results = []

def check(label, condition):
    assert condition, label
    results.append('PASS ' + label)
    print(results[-1], flush=True)

def unused_port():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]

@contextlib.contextmanager
def server(program, port, *args):
    with open(EVIDENCE / (program + '.log'), 'w') as log:
        process = subprocess.Popen([str(ROOT / 'bin' / program), str(port), *args], stdout=log, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 5
            while True:
                if process.poll() is not None:
                    raise RuntimeError(program + ' exited before listening')
                try:
                    with socket.create_connection(('127.0.0.1', port), .2):
                        break
                except OSError:
                    if time.monotonic() > deadline:
                        raise
                    time.sleep(.05)
            yield process
        finally:
            process.terminate()
            try:
                process.wait(timeout=7)
            except subprocess.TimeoutExpired:
                process.kill(); process.wait()

class Peer:
    def __init__(self, port, name):
        self.socket = socket.create_connection(('127.0.0.1', port), 3)
        self.socket.settimeout(3)
        self.pending = b''
        assert self.read().startswith(b'INFO')
        self.send('REGISTER\t' + name)
        assert self.read().startswith(b'OK')

    def send(self, line):
        self.socket.sendall(line.encode() + b'\n')

    def read(self):
        while b'\n' not in self.pending:
            data = self.socket.recv(65536)
            if not data: raise EOFError
            self.pending += data
        line, self.pending = self.pending.split(b'\n', 1)
        return line

    def join(self, room):
        self.send('JOIN\t' + room)
        assert self.read() == ('OK\tJoined ' + room).encode()

    def close(self):
        self.socket.close()

def run_threads():
    output = subprocess.check_output(['bin/thread_demo'], text=True)
    (EVIDENCE / 'thread_demo.log').write_text(output)
    check('pthread workers joined, total=14', 'total=14' in output)
    for p, c, n in [(2, 2, 10), (4, 3, 50), (1, 4, 5), (4, 1, 5)]:
        output = subprocess.check_output(['bin/bounded_buffer', str(p), str(c), str(n)], text=True, timeout=10)
        produced = list(map(int, re.findall(r'producer \d+ -> (\d+)', output)))
        consumed = list(map(int, re.findall(r'consumer \d+ <- (\d+)', output)))
        check(f'buffer {p} producers/{c} consumers/{n} items exactly once',
              sorted(produced) == list(range(1, p*n+1)) and collections.Counter(produced) == collections.Counter(consumed) and output.rstrip().endswith('PASS'))
        check(f'buffer {p}/{c} occupancy within 0..5', all(0 <= int(x) <= 5 for x in re.findall(r'count=(\d+)', output)))
        if p == c == 2: (EVIDENCE / 'bounded_buffer.log').write_text(output)
    process = subprocess.Popen(['bin/alternate', '2'], stdout=subprocess.PIPE, text=True)
    timestamps, lines = [], []
    started = time.monotonic()
    for line in process.stdout:
        timestamps.append(time.monotonic()); lines.append(line.strip())
    check('alternate exits normally', process.wait(timeout=5) == 0)
    check('binary flag alternates parent/child', lines == ['hello child', 'hello parent'] * 2)
    check('messages spaced one second apart', timestamps[0] - started >= .9 and all(b-a >= .9 for a,b in zip(timestamps,timestamps[1:])))
    (EVIDENCE / 'alternate.log').write_text('\n'.join(f'{t-started:.3f}s {line}' for t,line in zip(timestamps,lines)) + '\n')

def run_chat():
    port = unused_port()
    with server('chat_server', port):
        peers = [Peer(port, name) for name in ['alice','bob','carol']]
        try:
            alice,bob,carol = peers
            alice.join('study'); bob.join('study'); carol.join('other')
            alice.send('USERS'); users=alice.read()
            check('users scoped to room', b'alice' in users and b'bob' in users and b'carol' not in users)
            alice.send('ROOMS'); rooms=alice.read()
            check('multiple rooms listed', b'study' in rooms and b'other' in rooms)
            text=base64.b64encode('안녕 Linux'.encode()).decode()
            frame=('SAY\t'+text+'\n').encode()
            alice.socket.sendall(frame[:4]); alice.socket.sendall(frame[4:])
            expected=('CHAT\talice\tstudy\t'+text).encode()
            check('fragmented TCP record and UTF-8 chat', alice.read()==expected and bob.read()==expected)
            carol.socket.settimeout(.25)
            try: carol.read(); isolated=False
            except socket.timeout: isolated=True
            check('room isolation', isolated)
            carol.socket.settimeout(3)
            for data in [b'',b'Lab3\x00binary\xff\n',bytes(range(256))*1024]:
                filename=base64.b64encode('한글 sample.bin'.encode()).decode()
                alice.send('FILE\t'+filename+'\t'+base64.b64encode(data).decode())
                alice.read(); fields=bob.read().split(b'\t')
                check(f'file transfer {len(data)} bytes', fields[:3]==[b'FILE',b'alice',b'study'] and base64.b64decode(fields[4])==data)
            alice.socket.sendall(b'ROOMS\nUSERS\n')
            check('coalesced TCP records', alice.read().startswith(b'INFO') and alice.read().startswith(b'INFO'))
            alice.send('FILE\tYmFk\tnot-base64')
            check('malformed base64 refused', alice.read().startswith(b'ERROR'))
            with socket.create_connection(('127.0.0.1',port),3) as duplicate:
                duplicate.recv(4096); duplicate.sendall(b'REGISTER\talice\n')
                check('duplicate user refused', b'Name already in use' in duplicate.recv(4096))
            bob.close()
            carol.send('SAY\t'+base64.b64encode(b'still connected').decode())
            check('server survives a peer disconnect',carol.read().startswith(b'CHAT\tcarol\tother'))
        finally:
            for peer in peers: peer.close()

def run_http():
    port=unused_port()
    with server('http_server',port,str(ROOT/'07-http-cgi'/'www')):
        def request(method,path,body=None,headers=None):
            connection=http.client.HTTPConnection('127.0.0.1',port,timeout=7)
            connection.request(method,path,body=body,headers=headers or {})
            response=connection.getresponse(); result=(response.status,response.read()); connection.close()
            return result
        status,body=request('GET','/')
        check('HTTP GET static HTML',status==200 and b'Lab3 HTTP GET / POST / CGI' in body)
        data=b'message=hello&name=Linux'
        check('HTTP POST body',request('POST','/echo',data)==(200,data))
        status,body=request('GET','/cgi-bin/hello.py?name=Linux')
        check('CGI GET QUERY_STRING',status==200 and b'Hello, Linux!' in body and b'method=GET' in body)
        status,body=request('POST','/cgi-bin/hello.py',b'name=Lab3+student',{'Content-Type':'application/x-www-form-urlencoded'})
        check('CGI POST stdin',status==200 and b'Hello, Lab3 student!' in body and b'method=POST' in body)
        check('HTTP missing file 404',request('GET','/missing.txt')[0]==404)
        check('HTTP unsupported method 405',request('DELETE','/')[0]==405)
        check('HTTP invalid URL 400',request('GET','/%00')[0]==400)
        check('HTTP traversal blocked',request('GET','/%2e%2e/http_server.c')[0]==403)
        check('HTTP oversized POST refused',request('POST','/echo',headers={'Content-Length':'999999'})[0]==413)
        with socket.create_connection(('127.0.0.1',port),3) as s:
            s.sendall(b'POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1\r\nContent-Length: 1\r\n\r\nx')
            check('duplicate Content-Length refused',b'400' in s.recv(4096).split(b'\r\n')[0])
        with socket.create_connection(('127.0.0.1',port),3) as s:
            s.sendall(b'POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\n\r\nhe')
            time.sleep(.05); s.sendall(b'llo'); received=b''
            while True:
                block=s.recv(4096)
                if not block: break
                received+=block
            check('fragmented POST body reassembled',received.endswith(b'hello') and b'200 OK' in received)

if __name__=='__main__':
    try: run_threads(); run_chat(); run_http()
    finally: (EVIDENCE/'integration.log').write_text('\n'.join(results)+'\n')
    print(f'ALL {len(results)} CHECKS PASSED')
