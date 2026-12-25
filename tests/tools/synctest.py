#!/usr/bin/env python3
"""Distort known-good subtitles in the usual ways and check what the repair makes of them.
synctest.py MOVIE [case ...]"""
import sys, random, subprocess, pathlib, re, os, statistics as st
from concurrent.futures import ThreadPoolExecutor
R = pathlib.Path(__file__).resolve().parents[2]; movie = pathlib.Path(sys.argv[1]).resolve(); out = R/'build/sync'; out.mkdir(exist_ok=True)
rng = random.Random(3); truth = []
ref = movie.with_suffix('.ref.tsv')
if '--srt' in sys.argv:                                                      # known-good subtitles instead
    i = sys.argv.index('--srt'); g = open(sys.argv[i+1], errors='replace').read(); del sys.argv[i:i+2]; ref = '/dev/null'
    t = lambda h, m, s, ms: int(h)*3600+int(m)*60+int(s)+int(ms)/1000
    truth = [(t(*x[:4]), t(*x[4:])) for x in re.findall(r'(\d+):(\d+):(\d+),(\d+) --> (\d+):(\d+):(\d+),(\d+)', g)]
for l in open(ref):
    a, b, _ = l.split('\t', 2); a, b = float(a), float(b); n = max(1, round((b - a) / rng.uniform(3, 5)))
    for k in range(n):
        if rng.random() < .1: continue                                      # untranslated lines
        truth.append((a + (b-a)*k/n + rng.gauss(0, .12), a + (b-a)*(k+1)/n + rng.uniform(-.1, .6)))
    if rng.random() < .1: truth.append((b + .2, b + 1.6))                   # (door slams)
end = truth[-1][1]
CASES = {'intime': lambda t: t, 'late2': lambda t: t+2.3, 'early7': lambda t: t-7, 'late45': lambda t: t+45, 'early0.6': lambda t: t-.6,
  'pal': lambda t: t*24/25, 'ntsc': lambda t: t*25/23.976+1, 'drift': lambda t: t*1.001, 'adbreak': lambda t: t+(12 if t > end*.45 else 0),
  'parts3': lambda t: t+(1.5 if t < end*.3 else 9 if t < end*.7 else -4), 'intro': lambda t: t+(0 if t < end*.08 else 32)}
stamp = lambda t: '%02d:%02d:%02d,%03d' % (t//3600, t//60%60, t%60, round(t*1000)%1000)
def run(c):
    f = CASES[c] if c in CASES else None; r2 = random.Random(5)
    cues = [(f(a), f(b), i) for i, (a, b) in enumerate(truth)] if f else []
    if c == 'othermovie':
        t = 5
        while t < end: d = r2.uniform(1, 5); cues.append((t, t+d, len(cues))); t += d + r2.choice([.1, .2, 1, 4, 12])
    cues = [x for x in cues if x[0] >= 0]; src = out/f'{c}.srt'; res = out/f'{c}.fixed.srt'; res.unlink(missing_ok=True)
    src.write_text(''.join(f'{i+1}\n{stamp(a)} --> {stamp(b)}\nline {k}\n\n' for i, (a, b, k) in enumerate(cues)))
    p = subprocess.run([str(R/'build/translate-vlc'), 'sync', str(movie), str(src), '-o', str(res)], capture_output=True, text=True, env={**os.environ, 'TRANSLATE_VLC_CACHE': str(R/f'build/cache-sync-{c}')})
    why = ' '.join(re.findall(r'match .*', p.stderr))
    if not res.exists(): return c, None, why or p.stderr[-300:]
    err = []
    for m in re.finditer(r'(\d+):(\d+):(\d+),(\d+) -->.*\nline (\d+)', res.read_text()):
        h, mi, s, ms, k = map(int, m.groups()); err.append(abs(h*3600+mi*60+s+ms/1000-truth[k][0]))
    return c, sorted(err), why
want = sys.argv[2:] or [*CASES, 'othermovie']; bad = 0
with ThreadPoolExecutor(4) as ex:
    for c, e, why in ex.map(run, want):
        keep = c in ('intime', 'othermovie')
        ok = (e is None) == keep and (e is None or (st.median(e) < .25 and e[int(len(e)*.95)] < .6)); bad += not ok
        print(f'{"ok  " if ok else "FAIL"} {c:10}', 'left alone' if e is None else f'median {st.median(e):.2f}s  95% {e[int(len(e)*.95)]:.2f}s  max {e[-1]:.2f}s', '|', why, flush=True)
sys.exit(bad > 0)
