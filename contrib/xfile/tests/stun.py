"""STUN fixture for the product route collector; no public observer is contacted."""
import socket
import struct
import subprocess
import sys
import threading


def check(tool, ip, fault):
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    probe.bind(('127.0.0.1', 0))
    probe.settimeout(0.2)
    stop = threading.Event()
    seen = []
    errors = []

    def server():
        try:
            while not stop.is_set():
                try:
                    msg, peer = probe.recvfrom(2048)
                except socket.timeout:
                    continue
                assert len(msg) == 20 and msg[:8] == bytes.fromhex('000100002112a442')
                seen.append(msg[8:])
                family = 2 if ':' in ip else 1
                addr = socket.inet_pton(socket.AF_INET6 if family == 2 else socket.AF_INET, ip)
                masked = bytes(x ^ y for x, y in zip(addr, msg[4:]))
                # A deliberately privileged UDP mapped port must never become a TCP candidate.
                value = struct.pack('!BBH', 0, family, 23 ^ 0x2112) + masked
                tx = msg[8:] if fault != 'transaction' else bytes(x ^ 255 for x in msg[8:])
                length = len(value) + (4 if fault == 'length' else 0)
                attrs = struct.pack('!HH', 0x0020, length) + value
                reply = struct.pack('!HH', 0x0101, len(attrs)) + msg[4:8] + tx + attrs
                probe.sendto(reply, peer)
        except BaseException as exc:
            errors.append(exc)

    thread = threading.Thread(target=server)
    thread.start()
    try:
        endpoint = '127.0.0.1:%d' % probe.getsockname()[1]
        output = subprocess.check_output([tool, 'xfile-route', endpoint], timeout=8, text=True)
    finally:
        stop.set()
        thread.join(2)
        probe.close()
    assert not errors and seen and not thread.is_alive(), (errors, seen)
    local, mapped, tcp = output.splitlines()
    assert local and mapped == ('' if fault else ip) and 1024 <= int(tcp) <= 65535, output
    return seen[0]


if __name__ == '__main__':
    tool = sys.argv[1]
    ids = {check(tool, '203.0.113.7', None), check(tool, '2001:db8::88', None),
           check(tool, '203.0.113.7', 'transaction'), check(tool, '203.0.113.7', 'length')}
    assert len(ids) == 4
    local, wan, port = subprocess.check_output([tool, 'xfile-route', 'off'], text=True).splitlines()
    assert local and not wan and int(port) >= 1024
    print('PASS UDP STUN mapped IPv4/IPv6, fresh transaction, wrong transaction and malformed '
          'length rejected, TCP port preserved, observer disabled')
