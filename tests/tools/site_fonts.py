#!/usr/bin/env python3
"""Trim Noto Sans (Debian packages fonts-noto-core, -extra, -cjk) to the letters the project page uses."""
import json, pathlib, re, subprocess, sys
S = pathlib.Path(__file__).resolve().parents[2]/'site'
clips = json.loads(re.search(r'const CLIPS = (.*);\n', (S/'data.js').read_text(encoding='utf-8'))[1])
text = lambda *codes: ''.join(c['native'] + ''.join(x[2] for x in c['spoken']) for c in clips if c['code'] in codes)
N, C = '/usr/share/fonts/truetype/noto/', '/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc'
LATIN = '--unicodes=U+20-7E,U+A0,U+2013,U+2014,U+2018,U+2019,U+201C,U+201D,U+203A,U+2026'
def sub(src, out, *a): subprocess.run([sys.executable, '-m', 'fontTools.subset', src, f'--output-file={S}/fonts/{out}.woff2', '--flavor=woff2', *a], check=True)
sub(N+'NotoSans-Regular.ttf', 'latin', LATIN)
sub(N+'NotoSans-SemiBold.ttf', 'latin-semibold', LATIN)
sub(N+'NotoSans-ExtraCondensedBlack.ttf', 'latin-black', LATIN)
sub(N+'NotoSansDevanagari-CondensedBlack.ttf', 'deva', '--layout-features=*', '--text=' + text('hi'))
sub(N+'NotoSansTamil-CondensedBlack.ttf', 'taml', '--layout-features=*', '--text=' + text('ta'))
sub(C, 'ja', '--font-number=0', '--text=' + text('ja'))
sub(C, 'ko', '--font-number=1', '--text=' + text('ko'))
sub(C, 'zh', '--font-number=2', '--text=' + text('zh'))
