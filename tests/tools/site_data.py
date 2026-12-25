#!/usr/bin/env python3
"""Cut the clips on the project page and pack their subtitles, as the engine wrote them, into site/data.js.
Run tests/tools/gen.sh on the test movies first."""
import json, pathlib, re, subprocess, numpy as np
R = pathlib.Path(__file__).resolve().parents[2]; S = R/'site'
CLIPS = [('hi', 'hi', 'Hindi', 'हिन्दी', 2.4, 41.8), ('ta', 'ta', 'Tamil', 'தமிழ்', 2.5, 38.8), ('ja', 'ja', 'Japanese', '日本語', 3.6, 37.8),
         ('zh', 'cmn_hans', 'Chinese', '中文', 5.1, 33.1), ('ko', 'ko', 'Korean', '한국어', 2.4, 43.2)]
sec = lambda x: (lambda h, m, s: int(h)*3600 + int(m)*60 + float(s.replace(',', '.')))(*x.split(':'))
def srt(p, a, b):
    out = []
    for m in re.finditer(r'(\S+) --> (\S+)\n((?:.+\n?)+)', open(p, encoding='utf-8').read()):
        s, e = sec(m[1]), sec(m[2])
        if s >= a - .1 and e <= b + .3: out.append([round(s - a, 2), round(e - a, 2), m[3].strip()])
    return out
data = []
for code, name, english, native, a, b in CLIPS:
    pcm = subprocess.run(['ffmpeg', '-v', 'error', '-ss', str(a), '-to', str(b), '-i', R/f'tests/media/{name}.mkv', '-vn', '-ac', '1', '-ar', '16000', '-f', 'f32le', '-'], capture_output=True, check=True).stdout
    x = np.frombuffer(pcm, np.float32); n = 240; w = len(x)//n
    p = np.sqrt((x[:n*w].reshape(n, w)**2).mean(1)); p = (p/p.max()*99).astype(int).tolist()
    subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'f32le', '-ar', '16000', '-ac', '1', '-i', '-', '-af', 'volume=1.6,alimiter=limit=0.95', '-ar', '32000', '-c:a', 'aac', '-b:a', '56k', '-movflags', '+faststart', S/f'clips/{code}.m4a'], input=pcm, check=True)
    data.append(dict(code=code, name=english, native=native, length=round(b - a, 2), peaks=p, spoken=srt(R/f'build/{name}.{code}.ai.srt', a, b), english=srt(R/f'build/{name}.en.ai.srt', a, b)))
rows = [l.split('\t') for l in open(R/'tests/media/long.ref.tsv', encoding='utf-8')]
t0 = float(rows[3][0]) - 2; voice = [[round(float(r[0]) - t0, 2), round(float(r[1]) - t0, 2)] for r in rows if t0 <= float(r[0]) and float(r[1]) < t0 + 90]
(S/'data.js').write_text('// made by tests/tools/site_data.py\nconst CLIPS = ' + json.dumps(data, ensure_ascii=False) + ';\nconst VOICE = ' + json.dumps(voice) + ';\n', encoding='utf-8')
print([(d['code'], len(d['spoken']), len(d['english'])) for d in data], voice)
