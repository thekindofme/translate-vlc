#!/bin/bash
# rig.sh start MOVIE [vlc args] | cmd "seek 30" | shot NAME | stop | engine-start | engine-stop
# Needs: xvfb xdotool x11-apps ffmpeg python3
# Plays a movie in the VLC snap on an invisible screen, without sound, with its own
# settings folder, against a test copy of the engine.
R="$(cd "$(dirname "$0")/../.." && pwd)"; D=77
T=$HOME/snap/vlc/common/tvlc-test
export DISPLAY=:$D
case $1 in
engine-start)
  mkdir -p $T/sock; export TRANSLATE_VLC_MODELS=$R/models TRANSLATE_VLC_GPU_CACHE=$R/build/gpu TRANSLATE_VLC_RUNTIME=$R/build/runtime TRANSLATE_VLC_CACHE=${CACHE:-$R/build/cache-vlc}
  [ -n "$KEEP" ] || rm -rf $TRANSLATE_VLC_CACHE
  setsid $R/build/translate-vlc serve $T/sock/translate-vlc.sock > $R/build/serve.log 2>&1 & echo $! > $R/build/serve.pid;;
engine-stop) kill ${2:--TERM} $(cat $R/build/serve.pid);;
start)
  sleep 0.5
  shift; mkdir -p $T/{plugins,home,media}; cp $R/build/libaisubs_plugin.so $T/plugins/
  pgrep -f "Xvfb :$D" >/dev/null || { setsid Xvfb :$D -screen 0 1280x760x24 -nolisten tcp >/dev/null 2>&1 & sleep 1; }
  rm -f $T/rc.sock
  WAYLAND_DISPLAY= XDG_SESSION_TYPE=x11 QT_QPA_PLATFORM=xcb TRANSLATE_VLC_PLUGINS=$T/plugins TRANSLATE_VLC_HOME=$T/home TRANSLATE_VLC_SOCKET_DIR=$T/sock \
   setsid $R/launcher.sh --config=$T/home/vlcrc --no-one-instance --extraintf aisubs:oldrc --rc-unix $T/rc.sock --rc-fake-tty --aout dummy --vout xcb_x11 --no-qt-privacy-ask --no-video-title-show --avcodec-hw none --verbose 2 "$@" > $R/build/vlc.log 2>&1 & echo $! > $R/build/vlc.pid;;
cmd) printf '%s\n' "$2" | timeout 3 python3 -c "
import socket,sys,time
s=socket.socket(socket.AF_UNIX);s.connect('$T/rc.sock');s.settimeout(.4)
s.sendall(sys.stdin.read().encode())
try:
  while 1:
    d=s.recv(65536)
    if not d: break
    sys.stdout.write(d.decode(errors='replace'))
except TimeoutError: pass";;
shot) xwd -root -silent | ffmpeg -v error -y -f xwd_pipe -i - $R/build/shot-$2.png;;
fit) for w in $(xdotool search --onlyvisible --name 'VLC media player'); do xdotool windowmove $w 0 0 windowsize $w 1280 760; done;;
key) shift; xdotool "$@";;
stop) $0 cmd quit; sleep 1;;
esac
