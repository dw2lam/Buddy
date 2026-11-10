#!/usr/bin/env python3
"""scripts/spotify_auth.py CLIENT_ID [--port 8888] [--serial /dev/cu.usbmodemXXXX]

Links the gadget's Spotify app to your account, once.

Before: make an app at https://developer.spotify.com/dashboard (any name), add
the redirect URI http://127.0.0.1:8888/callback, tick "Web API", and copy its
Client ID. The board must be plugged in by USB and running.

This opens Spotify's sign-in page in your browser (Authorization Code with
PKCE: no client secret), catches the answer on 127.0.0.1, swaps it for a
refresh token, and sends the client id and refresh token to the board over
the USB console (spotify.client=, spotify.token=), which keeps them in its
NVS. The token is never printed or written to disk here.
Controls (play, pause, skip, volume) need Spotify Premium.
"""
import argparse, base64, glob, hashlib, http.server, json, os, secrets, subprocess, sys, termios, threading, time
import urllib.parse, urllib.request

SCOPES = 'user-read-playback-state user-modify-playback-state user-read-currently-playing'


def pkce():
    verifier = base64.urlsafe_b64encode(secrets.token_bytes(48)).rstrip(b'=').decode()
    challenge = base64.urlsafe_b64encode(hashlib.sha256(verifier.encode()).digest()).rstrip(b'=').decode()
    return verifier, challenge


def wait_for_code(port, state):
    got = {}

    class H(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
            ok = q.get('state', [''])[0] == state and 'code' in q
            if ok:
                got['code'] = q['code'][0]
            else:
                got['error'] = q.get('error', ['no code'])[0]
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.end_headers()
            msg = 'Linked. You can close this tab.' if ok else 'Spotify said: ' + got['error']
            self.wfile.write(('<p style="font:20px -apple-system">%s</p>' % msg).encode())

        def log_message(self, *a):
            pass

    srv = http.server.HTTPServer(('127.0.0.1', port), H)
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    end = time.time() + 300
    while not got and time.time() < end:
        time.sleep(0.2)
    srv.shutdown()
    return got


def token(client_id, code, verifier, redirect):
    body = urllib.parse.urlencode({'grant_type': 'authorization_code', 'code': code, 'redirect_uri': redirect,
                                   'client_id': client_id, 'code_verifier': verifier}).encode()
    req = urllib.request.Request('https://accounts.spotify.com/api/token', data=body,
                                 headers={'Content-Type': 'application/x-www-form-urlencoded'})
    with urllib.request.urlopen(req, timeout=20) as r:
        return json.load(r)


def send(port, lines):
    import serial
    s = serial.Serial(port, 115200, timeout=0.2)
    try:   # closing drops DTR, which with RTS resets the chip: keep them
        a = termios.tcgetattr(s.fd)
        a[2] &= ~termios.HUPCL
        termios.tcsetattr(s.fd, termios.TCSANOW, a)
    except Exception:
        pass
    oks = 0
    for line in lines:
        s.write(('>' + line + '\n').encode())
        s.flush()
        buf, end = b'', time.time() + 5
        while time.time() < end and b'@spotify ok' not in buf:
            buf += s.read(4096)
        oks += b'@spotify ok' in buf
    s.close()
    return oks == len(lines)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('client_id')
    ap.add_argument('--port', type=int, default=8888)
    ap.add_argument('--serial', default=None)
    a = ap.parse_args()
    port = a.serial or next(iter(sorted(glob.glob('/dev/cu.usbmodem*'))), None)
    if not port:
        sys.exit('Plug the board in by USB first.')
    redirect = 'http://127.0.0.1:%d/callback' % a.port
    verifier, challenge = pkce()
    state = secrets.token_urlsafe(16)
    url = 'https://accounts.spotify.com/authorize?' + urllib.parse.urlencode({
        'client_id': a.client_id, 'response_type': 'code', 'redirect_uri': redirect, 'scope': SCOPES,
        'code_challenge_method': 'S256', 'code_challenge': challenge, 'state': state})
    print('Opening Spotify sign-in in your browser...')
    subprocess.run(['open', url], check=False)
    got = wait_for_code(a.port, state)
    if 'code' not in got:
        sys.exit('Not linked: %s' % got.get('error', 'timed out'))
    t = token(a.client_id, got['code'], verifier, redirect)
    rt = t.get('refresh_token')
    if not rt:
        sys.exit('Spotify gave no refresh token.')
    if send(port, ['spotify.client=' + a.client_id, 'spotify.token=' + rt]):
        print('Linked. Open Spotify on the gadget.')
    else:
        sys.exit("Couldn't reach the board's console; is it running?")


if __name__ == '__main__':
    main()
