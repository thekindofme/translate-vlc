#!/usr/bin/env python3
"""Stand-in for the VLC plugin: opens a movie at the engine and plays it in real time.
client.py SOCKET MOVIE [--at S] [--for S] [--select ID] [--seek T:S ...] [--sub FILE] [--audio N]"""
import argparse, socket, time
a = argparse.ArgumentParser(); a.add_argument('sock'); a.add_argument('movie'); a.add_argument('--at', type=float, default=0)
a.add_argument('--for', dest='dur', type=float, default=30); a.add_argument('--select', type=int); a.add_argument('--seek', nargs='*', default=[])
a.add_argument('--sub'); a.add_argument('--audio', type=int, default=0); a.add_argument('--done', action='store_true', help='stop once tracks 0 and 1 have shown something'); a = a.parse_args()
s = socket.socket(socket.AF_UNIX); s.connect(a.sock); s.settimeout(.1)
T = time.time(); base, t0 = a.at, T
send = lambda *f: s.sendall(('\t'.join(map(str, f)) + '\n').encode())
send('HELLO', 1); send('OPEN', a.movie); send('POS', int(base * 1000)); send('AUDIO', a.audio)
if a.sub: send('SUB', a.sub)
seeks = sorted((float(x.split(':')[0]), float(x.split(':')[1])) for x in a.seek)
buf, seen, n, late, last, picked = b'', {}, {}, 0, time.time(), False
say = lambda *x: print(f'{time.time()-T:7.2f}', *x, flush=True)
while time.time() - T < a.dur:
    now = time.time()
    if seeks and now - T > seeks[0][0]: base, t0 = seeks.pop(0)[1], now; say('SEEK to', base); seen.clear()
    pos = base + now - t0
    if now - last > .2: send('POS', int(pos * 1000)); last = now
    try: d = s.recv(65536)
    except TimeoutError: continue
    if not d: say('engine closed the connection'); break
    buf += d
    while b'\n' in buf:
        l, buf = buf.split(b'\n', 1); f = l.decode().split('\t')
        if f[0] == 'CUE':
            n[f[1]] = n.get(f[1], 0) + 1
            if int(f[4]) > pos * 1000 and f[1] not in seen: seen[f[1]] = 1; say(f'first useful cue on track {f[1]}, playing {pos:.1f}s, cue at {int(f[3])/1000:.1f}s:', f[5][:80])
        else: say(*f)
        if a.done and '0' in seen and len(seen) > 1: a.dur = 0
        if f[0] == 'TRACK' and a.select is not None and int(f[1]) == a.select and not picked: picked = True; send('SELECT', a.select)
say('cues', n)
