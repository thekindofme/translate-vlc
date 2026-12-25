#!/usr/bin/env python3
"""Random remote control presses for the VLC that rig.sh started, for 30 seconds."""
import socket, random, time, os
s = socket.socket(socket.AF_UNIX); s.connect(os.path.expanduser('~/snap/vlc/common/tvlc-test/rc.sock')); s.settimeout(.01); r = random.Random(2); t = time.time(); n = 0
while time.time() - t < 30:
    c = r.choice(['seek %d' % r.randrange(170)]*4 + ['strack 368640', 'strack -1', 'strack 368650', 'atrack 1', 'atrack 2', 'next', 'prev', 'pause', 'rate 2', 'rate 1', 'stop', 'play'])
    s.sendall((c + '\n').encode()); n += 1
    try: s.recv(65536)
    except TimeoutError: pass
    time.sleep(r.choice([.02, .1, .4, 1]))
print(n, 'commands')
