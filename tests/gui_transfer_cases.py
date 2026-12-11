#!/usr/bin/env python3
"""Exercise error/cancel paths in an actual Qt receiver using a controlled TCP peer.

The client self-test exits 1 when no file completed successfully; that is expected
in these negative cases. We also require its transcript, screenshot and filesystem
state to agree with the rejected/cancelled transfer, so an arbitrary crash fails.
"""
import base64
import hashlib
import os
from pathlib import Path
import shutil
import socket
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
EVIDENCE = ROOT / 'evidence' / 'enhanced' / 'gui-cases'
EVIDENCE.mkdir(parents=True, exist_ok=True)


def encoded(data):
    return base64.b64encode(data)


class Connection:
    def __init__(self, connection):
        self.socket = connection
        self.pending = b''
        self.trace = []

    def send(self, *fields):
        line = b'\t'.join(field if isinstance(field, bytes) else str(field).encode() for field in fields)
        self.socket.sendall(line + b'\n')
        self.trace.append('SERVER ' + line.split(b'\t', 1)[0].decode() + ' ' + str(len(line)) + ' bytes')

    def read(self):
        while b'\n' not in self.pending:
            data = self.socket.recv(65536)
            if not data:
                raise EOFError
            self.pending += data
        line, self.pending = self.pending.split(b'\n', 1)
        self.trace.append('CLIENT ' + line.decode(errors='replace'))
        return line


def run_case(case):
    with tempfile.TemporaryDirectory(prefix='lab3-gui-negative-') as temporary:
        directory = Path(temporary)
        received = directory / 'bob-received'
        if case == 'blocked-folder':
            received.write_bytes(b'This regular file must not be replaced.')
        with socket.socket() as listener:
            listener.bind(('127.0.0.1', 0))
            listener.listen(1)
            listener.settimeout(4)
            env = os.environ.copy()
            env.setdefault('QT_QPA_PLATFORM', 'offscreen')
            log_path = EVIDENCE / (case + '-qt.log')
            with log_path.open('wb') as log:
                process = subprocess.Popen(
                    [str(ROOT / 'bin/messenger'), '--self-test', 'bob', str(directory), str(listener.getsockname()[1])],
                    cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT)
                try:
                    connection, _ = listener.accept()
                    with connection:
                        connection.settimeout(3)
                        peer = Connection(connection)
                        peer.send('INFO', 'Controlled GUI error-path test')
                        assert peer.read() == b'REGISTER\tbob'
                        peer.send('OK', 'Registered; joined lobby')
                        assert peer.read() == b'JOIN\tstudy'
                        peer.send('OK', 'Joined study')
                        peer.send('CHAT', 'alice', 'study', encoded('Hello from alice 한글'.encode()))
                        peer.send('CHAT', 'bob', 'study', encoded('Hello from bob 한글'.encode()))
                        data = bytes(range(256)) * 256
                        digest = hashlib.sha256(data).hexdigest().encode()
                        if case == 'bad-hash':
                            digest = b'0' * 64
                        peer.send('FBEGIN', 'alice', 'study', case, encoded('한글 sample.bin'.encode()), len(data), digest)
                        if case != 'blocked-folder':
                            peer.send('FDATA', 'alice', 'study', case, 0, encoded(data[:32768]))
                            if case == 'cancelled':
                                peer.send('FCANCEL', 'alice', 'study', case)
                            else:
                                peer.send('FDATA', 'alice', 'study', case, 1, encoded(data[32768:]))
                                peer.send('FEND', 'alice', 'study', case)
                        acknowledgements = []
                        deadline = time.monotonic() + 7
                        connection.settimeout(.25)
                        while time.monotonic() < deadline:
                            try:
                                line = peer.read()
                                if line.startswith(b'FACK\t'):
                                    acknowledgements.append(line.split(b'\t'))
                            except socket.timeout:
                                continue
                            except EOFError:
                                break
                        status = process.wait(timeout=3)
                        (EVIDENCE / (case + '-wire.log')).write_text('\n'.join(peer.trace) + '\n')
                    transcript_path = directory / 'bob.txt'
                    assert status == 1, 'negative GUI test must exit deliberately without successful completion'
                    assert transcript_path.exists(), 'GUI did not finish its self-test normally'
                    transcript = transcript_path.read_text()
                    screenshot = directory / 'bob.png'
                    assert screenshot.exists() and screenshot.stat().st_size > 1000, 'GUI screenshot missing'
                    shutil.copy2(transcript_path, EVIDENCE / (case + '.txt'))
                    shutil.copy2(screenshot, EVIDENCE / (case + '.png'))
                    if case == 'bad-hash':
                        assert len(acknowledgements) == 1 and acknowledgements[0][3] == b'ERROR'
                        assert b'SHA-256 mismatch' in base64.b64decode(acknowledgements[0][4])
                        assert 'SHA-256 mismatch' in transcript
                        assert received.is_dir() and not list(received.iterdir()), 'rejected file or temporary file remains'
                    elif case == 'blocked-folder':
                        assert len(acknowledgements) == 1 and acknowledgements[0][3] == b'ERROR'
                        assert 'Incoming file rejected:' in transcript
                        assert received.is_file() and received.read_bytes() == b'This regular file must not be replaced.'
                    else:
                        assert not acknowledgements, 'cancelled partial transfer must not acknowledge a saved file'
                        assert 'Incoming transfer cancelled by alice' in transcript
                        assert received.is_dir() and not list(received.iterdir()), 'cancelled temporary file remains'
                    assert 'Received file from alice' not in transcript, 'failure was displayed as successful save'
                    print('GUI CASE PASS:', case, flush=True)
                finally:
                    if process.poll() is None:
                        process.kill()
                        process.wait()


if __name__ == '__main__':
    for case in ['bad-hash', 'blocked-folder', 'cancelled']:
        run_case(case)
    (EVIDENCE / 'summary.log').write_text('PASS SHA-256 mismatch rejected with ERROR receipt and no saved file\n'
        'PASS blocked receive folder reports ERROR without replacing existing file\n'
        'PASS sender cancellation discards partial file and GUI does not report save success\n')
    print('ALL 3 ACTUAL QT ERROR/CANCEL CASES PASSED')
