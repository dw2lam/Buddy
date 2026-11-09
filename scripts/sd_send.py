#!/usr/bin/env python3
"""scripts/sd_send.py HOST PORT CODE LOCAL REMOTE [LOCAL REMOTE ...]

Sends files to the gadget's SD card over Wi-Fi (muse_sdrecv.c). Turn the
receiver on first with `>sd.serve=1` on the serial console; it answers
`@serve IP PORT CODE`. REMOTE is a path under /sdcard/.
"""
import os, socket, sys, time


def send(host, port, code, local, remote):
    size = os.path.getsize(local)
    s = socket.create_connection((host, port), timeout=30)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 1 << 20)
    s.sendall(('%s %s %d\n' % (code, remote, size)).encode())
    t0 = last = time.time()
    sent = 0
    with open(local, 'rb') as f:
        while True:
            b = f.read(64 * 1024)
            if not b:
                break
            s.sendall(b)
            sent += len(b)
            now = time.time()
            if now - last > 5:
                last = now
                print('  %s: %d%% (%.0f KB/s)' % (os.path.basename(local), sent * 100 // size, sent / 1024 / (now - t0)), flush=True)
    s.settimeout(120)
    reply = s.recv(64).decode().strip()
    s.close()
    dt = time.time() - t0
    print('%s -> %s: %s, %.0f s, %.0f KB/s' % (local, remote, reply, dt, size / 1024 / dt), flush=True)
    return reply.startswith('OK')


def main():
    host, port, code = sys.argv[1], int(sys.argv[2]), sys.argv[3]
    pairs = sys.argv[4:]
    ok = all(send(host, port, code, pairs[i], pairs[i + 1]) for i in range(0, len(pairs), 2))
    sys.exit(0 if ok else 1)


if __name__ == '__main__':
    main()
