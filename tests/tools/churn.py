#!/usr/bin/env python3
"""Hammer the engine the way impatient people do: open, seek, switch, close, all at once,
plus broken files and garbage. churn.py ENGINE SECONDS MOVIE..."""
import sys, os, socket, random, time, threading, subprocess, pathlib, resource
R = pathlib.Path(__file__).resolve().parents[2]; exe, secs, movies = sys.argv[1], float(sys.argv[2]), [os.path.abspath(m) for m in sys.argv[3:]]
sock = str(R/f'build/s/churn{os.getpid()}.sock'); log = open(R/f'build/churn-{pathlib.Path(exe).name}.log', 'w')
junk = R/'build/junk'; junk.mkdir(exist_ok=True); (R/'build/s').mkdir(exist_ok=True); rng = random.Random(1)
(junk/'empty.mkv').write_bytes(b''); (junk/'noise.mp4').write_bytes(rng.randbytes(300000)); d = open(movies[0], 'rb').read(3000000)
(junk/'cut.mkv').write_bytes(d); b = bytearray(d)
for _ in range(400): b[rng.randrange(5000, len(b))] = rng.randrange(256)
(junk/'damaged.mkv').write_bytes(b); (junk/'text.mkv').write_text('hello\n'*1000); (junk/'bad.srt').write_bytes(rng.randbytes(20000))
files = movies*3 + [str(p) for p in junk.iterdir()] + ['/nowhere/x.mkv', str(junk), '/dev/zero']
p = subprocess.Popen([exe, 'serve', sock], stdout=log, stderr=log); time.sleep(3); end = time.time()+secs; stats = {'opened': 0, 'cues': 0, 'refused': 0}
def viewer(k):
    r = random.Random(k)
    while time.time() < end and p.poll() is None:
        try:
            s = socket.socket(socket.AF_UNIX); s.connect(sock); s.settimeout(.05); f = r.choice(files); stats['opened'] += 1
            s.sendall(f'HELLO\t1\nOPEN\t{f}\nPOS\t{r.randrange(0, 170000)}\nAUDIO\t0\n'.encode())
            if r.random() < .3: s.sendall(f'SUB\t{junk/"bad.srt"}\n'.encode())
            stop = time.time() + r.choice([.02, .5, 2, 8, 15]); buf = b''
            while time.time() < min(stop, end):
                x = r.random()
                if x < .06: s.sendall(f'POS\t{r.choice([0, -5, 10**15, r.randrange(170000)])}\n'.encode())
                elif x < .1: s.sendall(f'SELECT\t{r.choice([-1, 0, 10, 1000, 99999])}\n'.encode())
                elif x < .12: s.sendall(f'AUDIO\t{r.choice([0, 1, 2, -1])}\n'.encode())
                elif x < .13: s.sendall(r.randbytes(200) + b'\n')
                elif x < .14: s.sendall(b'OPEN\nPOS\n\n\t\t\nSUB\nCUE\t1\n')
                try: buf = s.recv(65536); stats['cues'] += buf.count(b'CUE\t')
                except TimeoutError: pass
            s.close()
        except OSError: stats['refused'] += 1; time.sleep(.1)
ts = [threading.Thread(target=viewer, args=(k,)) for k in range(6)]; [t.start() for t in ts]; [t.join() for t in ts]
alive = p.poll() is None; rss = [l for l in open(f'/proc/{p.pid}/status') if l.startswith(('VmRSS', 'Threads'))] if alive else []; fds = len(os.listdir(f'/proc/{p.pid}/fd')) if alive else 0
t = time.time(); p.terminate()
try: rc = p.wait(40)
except subprocess.TimeoutExpired: p.kill(); rc = 'did not stop'
text = open(log.name, errors='replace').read(); found = [l for l in text.splitlines() if 'Sanitizer' in l or 'runtime error' in l or 'terminate called' in l]
print(pathlib.Path(exe).name, stats, 'alive' if alive else 'DIED', *[x.split(':')[1].strip() for x in rss], f'{fds} files open, stop rc={rc} in {time.time()-t:.1f}s;', len(found), 'reports'); print('\n'.join(found[:8]))
