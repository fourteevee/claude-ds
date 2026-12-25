#!/usr/bin/env python3
"""test_voice.py <test_voice binary> <tmp dir>: runs it against a local server that parses the upload."""
import array, email, http.server, json, math, os, socket, subprocess, sys, threading, wave, io
exe, tmp = os.path.abspath(sys.argv[1]), sys.argv[2]
pcm = array.array('h', [int(9000 * math.sin(i / 9)) for i in range(40000)]).tobytes()
open(f'{tmp}/v.pcm', 'wb').write(pcm)
seen = []
class H(http.server.BaseHTTPRequestHandler):
    def log_message(s, *a): pass
    def do_POST(s):
        b = s.rfile.read(int(s.headers['Content-Length']))
        m = email.message_from_bytes(b'Content-Type: ' + s.headers['Content-Type'].encode() + b'\r\n\r\n' + b)
        f = {p.get_param('name', header='content-disposition'): p.get_payload(decode=True) for p in m.get_payload()}
        w = wave.open(io.BytesIO(f['file']))
        seen.append((s.headers['Authorization'], f['model'], f['language'], w.getparams()[:3], w.readframes(10**9) == pcm))
        code, r = {'/ok': (200, {'text': ' Hello there, d\u00e9j\u00e0 vu.'}), '/bad': (401, {'error': {'message': 'bad key'}}), '/err': (500, {'error': 'too busy'})}[s.path]
        r = json.dumps(r).encode(); s.send_response(code); s.send_header('Content-Length', str(len(r))); s.end_headers(); s.wfile.write(r)
srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H); threading.Thread(target=srv.serve_forever, daemon=True).start()
bad = 0
for path, want in (('/ok', 'Hello there, d\u00e9j\u00e0 vu.'), ('/bad', 'did not accept stt_key'), ('/err', 'HTTP 500: too busy')):
    r = subprocess.run([exe, f'http://127.0.0.1:{srv.server_port}{path}', f'{tmp}/v.pcm'], capture_output=True, text=True)
    if r.returncode or want not in r.stdout: bad += 1; print('FAIL', path, r.stdout, r.stderr[-800:])
# Cancel in the middle of a long recording: the upload stops, the server never gets all of it.
open(f'{tmp}/long.pcm', 'wb').write(pcm[:64000] + bytes(32000))
total = []
def sink(s):
    c, _ = s.accept(); n = 0
    while d := c.recv(65536): n += len(d)
    total.append(n)
raw = socket.create_server(('127.0.0.1', 0)); th = threading.Thread(target=sink, args=(raw,)); th.start()
r = subprocess.run([exe, f'http://127.0.0.1:{raw.getsockname()[1]}/ok', f'{tmp}/long.pcm', '8'], capture_output=True, text=True); th.join(10)
if r.returncode or 'reply: Cancelled' not in r.stdout or not total or total[0] > 48000: bad += 1; print('FAIL cancel', r.stdout, r.stderr[-800:], total)
if any(x != ('Bearer k-123', b'm-1', b'en', (1, 2, 16000), True) for x in seen) or len(seen) != 3: bad += 1; print('FAIL upload', seen)
print('Voice upload:', bad, 'failures'); sys.exit(bad != 0)
