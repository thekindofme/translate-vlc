#!/bin/bash
# Install AI subtitles for VLC, for the current user only. No root needed.
# Safe to run again: it updates what changed. Undo with ./uninstall.sh
# --build-only compiles in this folder and changes nothing else.
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"
DATA="${XDG_DATA_HOME:-$HOME/.local/share}"; APP=$DATA/translate-vlc; BIN=$HOME/.local/bin
UNITS="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user"; SNAP=$HOME/snap/vlc/common
MARK="# translate-vlc"          # on every file that replaces or shadows another
say() { printf '\n\033[1m%s\033[0m\n' "$*"; }
die() { echo "$*" >&2; exit 1; }

[ "$(uname -sm)" = "Linux x86_64" ] || die "This installer supports 64-bit Intel and AMD Linux only."
[ "$(id -u)" != 0 ] || die "Run this as yourself, without sudo."
need=; for c in ffmpeg:ffmpeg g++:g++ make:make curl:curl; do command -v "${c%:*}" >/dev/null || need+=" ${c#*:}"; done
[ -z "$need" ] || die "Some packages are missing. Run:  sudo apt install$need"
if [ "${1:-}" != --build-only ]; then
snap=; [ -x /snap/bin/vlc ] && snap=1
[ -n "$snap" ] || command -v vlc >/dev/null || die "Install VLC first."
ver=$( (if [ -n "$snap" ]; then snap list vlc | awk 'NR==2{print $2}'; else vlc --version 2>/dev/null | grep -oE '[0-9]+\.[0-9.]+' | head -1; fi) || true)
case $ver in 3.*) ;; *) die "This add-on is for VLC 3. Found: ${ver:-unknown}";; esac
if [ -n "$snap" ]; then PLUG=$SNAP/translate-vlc/plugins; else PLUG=$APP/plugins; fi
fi

# fetch SHA URL FILE: download with resume, and check
fetch() {
    [ -f "$3" ] && [ "$(sha256sum < "$3" | cut -d' ' -f1)" = "$1" ] && return
    curl -fL --retry 8 --retry-delay 3 --retry-all-errors -C - --progress-bar -o "$3.part" "$2" || die "Download failed: $2. Run ./install.sh again to continue where it stopped."
    [ "$(sha256sum < "$3.part" | cut -d' ' -f1)" = "$1" ] || { rm -f "$3.part"; die "Damaged download: $2. Run ./install.sh again."; }
    mv "$3.part" "$3"
}

say "1/5  Speech and translation engines"
mkdir -p dl third_party
fetch 6c5825c73f98f7413c66450fabb31e9c3213434f9491356aa78e09ea8964da6d \
    https://github.com/handy-computer/transcribe.cpp/releases/download/v0.6.0/transcribe-native-0.6.0-linux-x86_64-cpu-vulkan.tar.gz dl/vulkan.tgz
fetch b72fdefdb93d24ccef27c59a242dda51af07606549bf1db071e224bb8b02be21 \
    https://github.com/ggml-org/llama.cpp/releases/download/b13691/llama-b13691-bin-ubuntu-vulkan-x64.tar.gz dl/llama-b13691-bin-ubuntu-vulkan-x64.tar.gz
[ -e third_party/native-vulkan/transcribe-native-linux-x86_64-cpu-vulkan/libtranscribe.so ] || { mkdir -p third_party/native-vulkan; tar xzf dl/vulkan.tgz -C third_party/native-vulkan; }
[ -e third_party/llama/llama-server ] || { mkdir -p third_party/llama; tar xzf dl/llama-b13691-bin-ubuntu-vulkan-x64.tar.gz -C third_party/llama --strip-components=1; }

say "2/5  Building"
make -s -j"$(nproc)" all
[ "${1:-}" != --build-only ] || exit 0

say "3/5  Models (11 GB, only the first time)"
mkdir -p "$APP/models" "$APP/runtime" "$BIN" "$UNITS" "$PLUG" "$DATA/applications"
grep -v '^#' models.txt | while read -r sha repo file; do
    ok=$APP/models/.$file.ok
    [ -f "$ok" ] && [ -f "$APP/models/$file" ] && [ "$(cat "$ok")" = "$sha" ] && continue
    # a copy in the source folder saves the download (hard link where possible)
    [ -f "models/$file" ] && [ ! -f "$APP/models/$file" ] && { ln "models/$file" "$APP/models/$file" 2>/dev/null || cp "models/$file" "$APP/models/$file"; }
    echo "$file"
    fetch "$sha" "https://huggingface.co/$repo/resolve/main/$file" "$APP/models/$file"
    echo "$sha" > "$ok"
done

say "4/5  Installing"
systemctl --user stop translate-vlc.service 2>/dev/null || true
rm -rf "$APP/runtime.new"; mkdir -p "$APP/runtime.new/llama"
cp -r third_party/native-vulkan/transcribe-native-linux-x86_64-cpu-vulkan "$APP/runtime.new/speech"
cp -P third_party/llama/llama-server third_party/llama/*.so* third_party/llama/LICENSE "$APP/runtime.new/llama/"
rm -rf "$APP/runtime"; mv "$APP/runtime.new" "$APP/runtime"
install -m755 build/translate-vlc "$APP/translate-vlc"
install -m755 launcher.sh "$APP/vlc"
install -m644 build/libaisubs_plugin.so "$PLUG/libaisubs_plugin.so"
ln -sfn "$APP/translate-vlc" "$BIN/translate-vlc"
if [ ! -e "$BIN/vlc" ] || [ "$(readlink -f "$BIN/vlc")" = "$APP/vlc" ]; then ln -sfn "$APP/vlc" "$BIN/vlc"
else echo "Left your own $BIN/vlc alone. Start VLC with $APP/vlc to get AI subtitles there."; fi

# The app menu and double-clicked movies start VLC through this file.
if [ -n "$snap" ]; then src=/var/lib/snapd/desktop/applications/vlc_vlc.desktop; else src=$(ls /usr/share/applications/vlc.desktop /usr/local/share/applications/vlc.desktop 2>/dev/null | head -1); fi
if [ -n "$src" ] && [ -f "$src" ]; then
    dst=$DATA/applications/$(basename "$src")
    if [ -e "$dst" ] && ! grep -qF "$MARK" "$dst"; then echo "Left your own $dst alone."
    else { echo "$MARK: made by install.sh from $src"; sed -E "s#^(Try)?Exec=(env [^ ]+ )?(/snap/bin/|/usr/bin/)?vlc#\1Exec=$APP/vlc#" "$src"; } > "$dst"; fi
    update-desktop-database "$DATA/applications" 2>/dev/null || true
fi

# Started by the first movie, gone a few minutes after the last.
socks="ListenStream=%t/translate-vlc.sock"; [ -n "$snap" ] && socks+=$'\n'"ListenStream=$SNAP/translate-vlc.sock"
cat > "$UNITS/translate-vlc.socket" <<U
[Unit]
Description=AI subtitles for VLC

[Socket]
$socks
SocketMode=0600

[Install]
WantedBy=sockets.target
U
cat > "$UNITS/translate-vlc.service" <<U
[Unit]
Description=AI subtitles for VLC
StartLimitIntervalSec=0

[Service]
ExecStart=$APP/translate-vlc serve
Restart=on-failure
RestartSec=1
TimeoutStopSec=5
# plain files and local sockets are all it needs
PrivateNetwork=yes
NoNewPrivileges=yes
U
systemctl --user daemon-reload
systemctl --user enable --now translate-vlc.socket >/dev/null 2>&1
systemctl --user restart translate-vlc.socket

say "5/5  Preparing the graphics card (a minute or two, only the first time)"
stamp=$(cat "$APP/.warm" 2>/dev/null || true); now=$( (cat /proc/driver/nvidia/version 2>/dev/null; sha256sum models.txt dl/vulkan.tgz dl/llama*vulkan*) | sha256sum)
if [ "$stamp" != "$now" ]; then "$APP/translate-vlc" warmup > "$APP/warmup.log" 2>&1 && echo "$now" > "$APP/.warm" || echo "Skipped. The first movie will take longer to start."; fi
"$APP/translate-vlc" doctor
say "Done. Open a movie in VLC and choose Subtitle > Sub Track > AI English."
