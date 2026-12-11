#!/usr/bin/env python3
"""Real-socket tests for the chunked file protocol; no GUI/receiver mocks."""
import base64
import contextlib
import hashlib
import json
import re
from pathlib import Path
import socket
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[1]
EVIDENCE = ROOT / 'evidence' / 'enhanced'
EVIDENCE.mkdir(parents=True, exist_ok=True)
RESULTS = []
MAXIMUM = 256 * 1024
CHUNK = 32768


def check(label, condition):
    if not condition:
        raise AssertionError(label)
    RESULTS.append(label)
    print('PASS ' + label, flush=True)


def b64(data):
    return base64.b64encode(data).decode('ascii')


class Peer:
    def __init__(self, port, name):
        self.name = name
        self.socket = socket.create_connection(('127.0.0.1', port), timeout=3)
        self.socket.settimeout(3)
        self.pending = b''
        self.inbox = []
        self.take(lambda row: row[0] == 'INFO')
        self.send('REGISTER', name)
        self.exact('OK', 'Registered; joined lobby')

    def send(self, *fields):
        self.socket.sendall(('\t'.join(map(str, fields)) + '\n').encode('utf-8'))

    def record(self):
        while b'\n' not in self.pending:
            block = self.socket.recv(65536)
            if not block:
                raise EOFError(self.name + ' disconnected')
            self.pending += block
        row, self.pending = self.pending.split(b'\n', 1)
        return row.decode('utf-8').split('\t')

    def take(self, predicate, timeout=3):
        for index, row in enumerate(self.inbox):
            if predicate(row):
                return self.inbox.pop(index)
        deadline = time.monotonic() + timeout
        try:
            while time.monotonic() < deadline:
                self.socket.settimeout(max(.01, deadline - time.monotonic()))
                row = self.record()
                if predicate(row):
                    return row
                self.inbox.append(row)
        finally:
            self.socket.settimeout(3)
        raise AssertionError(self.name + ': expected record not found; inbox=' + repr(self.inbox))

    def exact(self, *fields):
        expected = list(map(str, fields))
        return self.take(lambda row: row == expected)

    def error(self, transfer_id, timeout=3):
        safe_id = transfer_id if re.fullmatch(r'[A-Za-z0-9_-]{1,40}', transfer_id) else '-'
        return self.take(lambda row: len(row) >= 3 and row[:2] == ['FERROR', safe_id], timeout=timeout)

    def idle(self, duration=.12):
        if self.inbox or b'\n' in self.pending:
            return False
        self.socket.settimeout(duration)
        try:
            row = self.record()
            self.inbox.append(row)
            return False
        except socket.timeout:
            return True
        finally:
            self.socket.settimeout(3)

    def join(self, room):
        self.send('JOIN', room)
        self.exact('OK', 'Joined ' + room)

    def close(self):
        if self.socket is not None:
            self.socket.close()
            self.socket = None


@contextlib.contextmanager
def session(names=('alice', 'bob', 'carol'), rooms=('study', 'study', 'other')):
    with socket.socket() as probe:
        probe.bind(('127.0.0.1', 0))
        port = probe.getsockname()[1]
    peers = []
    with (EVIDENCE / 'protocol-server.log').open('a') as log:
        process = subprocess.Popen([str(ROOT / 'bin' / 'chat_server'), str(port)],
                                   cwd=ROOT, stdout=log, stderr=subprocess.STDOUT)
        try:
            deadline = time.monotonic() + 5
            while True:
                try:
                    peer = Peer(port, names[0])
                    peers.append(peer)
                    break
                except ConnectionRefusedError:
                    if process.poll() is not None or time.monotonic() > deadline:
                        raise
                    time.sleep(.03)
            for name in names[1:]:
                peers.append(Peer(port, name))
            for peer, room in zip(peers, rooms):
                peer.join(room)
            yield peers, port
        finally:
            for peer in peers:
                peer.close()
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def begin(sender, receivers, transfer_id, data, room='study', fragment=False):
    name64 = b64('한글 sample.bin'.encode())
    digest = hashlib.sha256(data).hexdigest()
    fields = ['FBEGIN', transfer_id, name64, str(len(data)), digest]
    if fragment:
        wire = ('\t'.join(fields) + '\n').encode()
        sender.socket.sendall(wire[:3])
        time.sleep(.02)
        sender.socket.sendall(wire[3:])
    else:
        sender.send(*fields)
    sender.exact('FREADY', transfer_id, len(receivers))
    for receiver in receivers:
        receiver.exact('FBEGIN', sender.name, room, transfer_id, name64, len(data), digest)


def send_contents(sender, receivers, transfer_id, data, room='study', coalesced=False):
    frames = []
    for sequence, offset in enumerate(range(0, len(data), CHUNK)):
        frames.append(['FDATA', transfer_id, str(sequence), b64(data[offset:offset + CHUNK])])
    if coalesced and frames:
        sender.socket.sendall(('\n'.join('\t'.join(row) for row in frames) + '\n').encode())
    else:
        for frame in frames:
            sender.send(*frame)
    for receiver in receivers:
        restored = bytearray()
        for sequence, frame in enumerate(frames):
            row = receiver.exact('FDATA', sender.name, room, transfer_id, sequence, frame[3])
            restored.extend(base64.b64decode(row[5], validate=True))
        check('chunk payload exactly relayed: %s to %s' % (transfer_id, receiver.name), bytes(restored) == data)
    sender.send('FEND', transfer_id)
    for receiver in receivers:
        receiver.exact('FEND', sender.name, room, transfer_id)


def acknowledge(sender, receivers, transfer_id, room='study'):
    detail = b64(b'SHA-256 verified and saved')
    for index, receiver in enumerate(receivers):
        receiver.send('FACK', sender.name, transfer_id, 'OK', detail)
        sender.exact('FACK', receiver.name, room, transfer_id, 'OK', detail)
        if index + 1 < len(receivers):
            check('no FDONE before all recipients acknowledge: ' + transfer_id, sender.idle(.05))
    sender.exact('FDONE', transfer_id)
    check('FDONE follows receiver receipts: ' + transfer_id, True)


def test_success_and_limits():
    for size in (0, 13, 100003, MAXIMUM):
        with session(('alice', 'bob', 'carol', 'dave'), ('study', 'study', 'other', 'study')) as (peers, port):
            alice, bob, carol, dave = peers
            data = (bytes(range(256)) * ((size + 255) // 256))[:size]
            transfer_id = 'bytes_' + str(size)
            begin(alice, [bob, dave], transfer_id, data, fragment=True)
            send_contents(alice, [bob, dave], transfer_id, data, coalesced=True)
            check('other room receives no file frames: ' + transfer_id, carol.idle())
            acknowledge(alice, [bob, dave], transfer_id)
            check('other room receives no receipt: ' + transfer_id, carol.idle())


def test_recipient_snapshot():
    with session() as (peers, port):
        alice, bob, carol = peers
        begin(alice, [bob], 'snapshot', b'one chunk')
        dave = Peer(port, 'dave')
        peers.append(dave)
        dave.join('study')
        send_contents(alice, [bob], 'snapshot', b'one chunk')
        check('joining after FBEGIN receives no partial transfer', dave.idle())
        acknowledge(alice, [bob], 'snapshot')


def test_rejected_metadata():
    cases = [
        ('oversize', b64(b'a.bin'), str(MAXIMUM + 1), '0' * 64),
        ('negative', b64(b'a.bin'), '-1', '0' * 64),
        ('bad_hash', b64(b'a.bin'), '1', 'not-sha256'),
        ('bad/name', b64(b'a.bin'), '1', '0' * 64),
        ('bad_name64', 'invalid*base64', '1', '0' * 64),
    ]
    for transfer_id, name, size, digest in cases:
        with session() as (peers, port):
            alice, bob, carol = peers
            alice.send('FBEGIN', transfer_id, name, size, digest)
            alice.error(transfer_id)
            check('invalid metadata rejected: ' + transfer_id, bob.idle() and carol.idle())
    with session(('alice', 'carol'), ('study', 'other')) as (peers, port):
        alice, carol = peers
        alice.send('FBEGIN', 'no_peer', b64(b'a.bin'), 0, hashlib.sha256(b'').hexdigest())
        alice.error('no_peer')
        check('empty recipient set rejected', carol.idle())


def test_invalid_stream():
    for label, size, command in [
        ('wrong_sequence', 1, ('FDATA', 'bad', 1, b64(b'x'))),
        ('over_declared', 1, ('FDATA', 'bad', 0, b64(b'xx'))),
        ('chunk_oversize', MAXIMUM, ('FDATA', 'bad', 0, b64(b'x' * (CHUNK + 1)))),
        ('corrupt_base64', 1, ('FDATA', 'bad', 0, 'bad*data')),
        ('premature_end', 1, ('FEND', 'bad')),
    ]:
        with session() as (peers, port):
            alice, bob, carol = peers
            begin(alice, [bob], 'bad', b'x' * size)
            alice.send(*command)
            alice.error('bad')
            bob.exact('FCANCEL', 'alice', 'study', 'bad')
            check('invalid stream aborts both ends: ' + label, carol.idle())
    with session() as (peers, port):
        alice, bob, carol = peers
        begin(alice, [bob], 'malformed', b'x')
        alice.send('FDATA', 'malformed', 0)
        alice.error('malformed')
        bob.exact('FCANCEL', 'alice', 'study', 'malformed')
        check('malformed active-transfer frame cleans receiver state', True)
    with session() as (peers, port):
        alice, bob, carol = peers
        begin(alice, [bob], 'ended', b'')
        alice.send('FEND', 'ended')
        bob.exact('FEND', 'alice', 'study', 'ended')
        alice.send('FDATA', 'ended', 0, b64(b'x'))
        alice.error('ended')
        bob.exact('FCANCEL', 'alice', 'study', 'ended')
        check('data after FEND rejected', True)


def test_duplicate_and_capacity():
    with session() as (peers, port):
        alice, bob, carol = peers
        begin(alice, [bob], 'duplicate', b'x')
        alice.send('FBEGIN', 'duplicate', b64(b'a.bin'), 1, hashlib.sha256(b'x').hexdigest())
        alice.error('duplicate')
        bob.exact('FCANCEL', 'alice', 'study', 'duplicate')
        check('duplicate transfer ID aborts existing reception', True)
    with session() as (peers, port):
        alice, bob, carol = peers
        for index in range(4):
            begin(alice, [bob], 'active_' + str(index), b'x')
        alice.send('FBEGIN', 'fifth', b64(b'a.bin'), 1, hashlib.sha256(b'x').hexdigest())
        alice.error('fifth')
        check('per-sender concurrent transfer limit enforced', True)
        alice.send('FCANCEL', 'active_0')
        alice.exact('FCANCELLED', 'active_0')
        bob.exact('FCANCEL', 'alice', 'study', 'active_0')
        begin(alice, [bob], 'released', b'x')
        check('cancel releases transfer capacity', True)


def test_receipt_validation():
    with session() as (peers, port):
        alice, bob, carol = peers
        begin(alice, [bob], 'receipt', b'x')
        carol.send('FACK', 'alice', 'receipt', 'OK', b64(b'forged'))
        carol.error('receipt')
        check('nonrecipient cannot send a receipt', alice.idle())
        bob.send('FACK', 'alice', 'receipt', 'OK', b64(b'premature'))
        bob.error('receipt')
        check('success receipt before FEND refused', alice.idle())
        send_contents(alice, [bob], 'receipt', b'x')
        acknowledge(alice, [bob], 'receipt')
    with session(('alice', 'bob', 'dave'), ('study', 'study', 'study')) as (peers, port):
        alice, bob, dave = peers
        begin(alice, [bob, dave], 'save_error', b'x')
        detail = b64(b'Cannot save received file')
        bob.send('FACK', 'alice', 'save_error', 'ERROR', detail)
        alice.exact('FACK', 'bob', 'study', 'save_error', 'ERROR', detail)
        alice.error('save_error')
        dave.exact('FCANCEL', 'alice', 'study', 'save_error')
        check('receiver save failure reaches sender and aborts transfer', True)


def test_cancel_disconnect_and_join():
    with session() as (peers, port):
        alice, bob, carol = peers
        begin(alice, [bob], 'cancelled', b'abc')
        alice.send('FDATA', 'cancelled', 0, b64(b'a'))
        bob.exact('FDATA', 'alice', 'study', 'cancelled', 0, b64(b'a'))
        alice.send('FCANCEL', 'cancelled')
        alice.exact('FCANCELLED', 'cancelled')
        bob.exact('FCANCEL', 'alice', 'study', 'cancelled')
        check('midstream user cancellation reaches receiver', True)
    with session() as (peers, port):
        alice, bob, carol = peers
        begin(alice, [bob], 'sender_left', b'x')
        alice.close()
        bob.exact('FCANCEL', 'alice', 'study', 'sender_left')
        check('sender disconnect cancels partial reception', True)
    with session(('alice', 'bob', 'dave'), ('study', 'study', 'study')) as (peers, port):
        alice, bob, dave = peers
        begin(alice, [bob, dave], 'receiver_left', b'x')
        bob.close()
        alice.error('receiver_left')
        dave.exact('FCANCEL', 'alice', 'study', 'receiver_left')
        check('recipient disconnect aborts remaining transfer', True)
    for moving in ('alice', 'bob'):
        with session() as (peers, port):
            alice, bob, carol = peers
            begin(alice, [bob], 'moved', b'x')
            mover = alice if moving == 'alice' else bob
            mover.join('elsewhere')
            alice.error('moved')
            bob.exact('FCANCEL', 'alice', 'study', 'moved')
            check('room change aborts transfer: ' + moving, carol.idle())


def test_timeout():
    with session() as (peers, port):
        alice, bob, carol = peers
        begin(alice, [bob], 'stalled', b'one unfinished file')
        started = time.monotonic()
        error = alice.error('stalled', timeout=34)
        elapsed = time.monotonic() - started
        bob.exact('FCANCEL', 'alice', 'study', 'stalled')
        begin(alice, [bob], 'stalled', b'')
        check('30-second inactivity timeout cancels receiver and releases ID',
              28 <= elapsed < 34 and 'timed out' in error[2].lower())


if __name__ == '__main__':
    (EVIDENCE / 'protocol-server.log').write_text('')
    try:
        test_success_and_limits()
        test_recipient_snapshot()
        test_rejected_metadata()
        test_invalid_stream()
        test_duplicate_and_capacity()
        test_receipt_validation()
        test_cancel_disconnect_and_join()
        if '--quick' not in sys.argv[1:]:
            test_timeout()
    finally:
        (EVIDENCE / 'protocol.log').write_text('\n'.join('PASS ' + row for row in RESULTS) + '\n')
        (EVIDENCE / 'protocol.json').write_text(json.dumps({'passed': len(RESULTS), 'checks': RESULTS}, indent=2))
    print('STREAM PROTOCOL ALL %d CHECKS PASSED' % len(RESULTS))
