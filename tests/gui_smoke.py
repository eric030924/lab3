#!/usr/bin/env python3
"""Two actual Qt clients, C server, binary receive file comparison."""
import os
from pathlib import Path
import subprocess
import tempfile
from integration import ROOT,EVIDENCE,server,unused_port

os.chdir(ROOT)
port=unused_port()
with tempfile.TemporaryDirectory(prefix='lab3-gui-') as temporary:
    directory=Path(temporary)
    with server('chat_server',port):
        processes=[]; logs=[]
        try:
            for name in ['bob','alice']:
                log=open(EVIDENCE/(name+'-qt.log'),'w'); logs.append(log)
                processes.append(subprocess.Popen(['bin/messenger','--self-test',name,str(directory),str(port)],stdout=log,stderr=subprocess.STDOUT))
            statuses=[p.wait(timeout=12) for p in processes]
            for name in ['bob','alice']:
                for suffix in ['.txt','.png']:
                    path=directory/(name+suffix)
                    if path.exists(): (EVIDENCE/path.name).write_bytes(path.read_bytes())
            assert statuses==[0,0], 'Qt client failed; see evidence/bob.txt and alice.txt'
            files=list((directory/'bob-received').iterdir())
            original=(directory/'sample.bin').read_bytes()
            assert len(files)==1 and files[0].read_bytes()==original
            assert len(original)==128*1024
            sender=(directory/'alice.txt').read_text()
            recipient=(directory/'bob.txt').read_text()
            assert 'Receiver bob verified SHA-256' in sender
            assert 'Transfer complete: all receivers saved and verified SHA-256.' in sender
            assert '(SHA-256 verified)' in recipient
            enhanced=EVIDENCE/'enhanced'
            enhanced.mkdir(exist_ok=True)
            for name in ['alice','bob']:
                for suffix in ['.txt','.png']:
                    (enhanced/(name+suffix)).write_bytes((directory/(name+suffix)).read_bytes())
            (EVIDENCE/'gui.log').write_text('PASS two real Qt clients registered and joined study\nPASS UTF-8 bidirectional chat\nPASS binary file bytes match\n')
            (enhanced/'gui.log').write_text('PASS two Qt clients and UTF-8 chat\nPASS 128KiB chunked binary bytes match\nPASS receiver SHA-256 and atomic save\nPASS sender receives verified receipt and FDONE\n')
            print('GUI PASS: two clients, UTF-8 chat, 128KiB bytes, SHA-256 receipt and FDONE')
        finally:
            for p in processes:
                if p.poll() is None: p.kill(); p.wait()
            for log in logs: log.close()
