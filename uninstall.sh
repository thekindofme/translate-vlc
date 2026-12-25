#!/bin/bash
# Remove everything install.sh added. VLC itself and your movies are not touched.
# --keep-models keeps the 11 GB of downloads.
set -u
DATA="${XDG_DATA_HOME:-$HOME/.local/share}"; APP=$DATA/translate-vlc; UNITS="${XDG_CONFIG_HOME:-$HOME/.config}/systemd/user"
systemctl --user disable --now translate-vlc.socket translate-vlc.service 2>/dev/null
rm -f "$UNITS"/translate-vlc.{socket,service}; systemctl --user daemon-reload
for l in vlc translate-vlc; do case $(readlink "$HOME/.local/bin/$l") in "$APP"/*) rm -f "$HOME/.local/bin/$l";; esac; done
for d in vlc_vlc.desktop vlc.desktop; do grep -qsF "# translate-vlc" "$DATA/applications/$d" && rm -f "$DATA/applications/$d"; done
update-desktop-database "$DATA/applications" 2>/dev/null
rm -f "$HOME/snap/vlc/common/translate-vlc.sock" "$HOME/snap/vlc/common/translate-vlc/plugins/libaisubs_plugin.so"
rmdir "$HOME/snap/vlc/common/translate-vlc/plugins" "$HOME/snap/vlc/common/translate-vlc" 2>/dev/null
rm -rf "${XDG_CACHE_HOME:-$HOME/.cache}/translate-vlc"
if [ "${1:-}" = --keep-models ]; then find "$APP" -mindepth 1 -maxdepth 1 ! -name models -exec rm -rf {} +; else rm -rf "$APP"; fi
echo "Removed. VLC is back to how it was."
