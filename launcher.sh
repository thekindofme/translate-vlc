#!/bin/bash
# Start VLC with the AI subtitles add-on. If anything is missing, plain VLC starts.
DATA="${XDG_DATA_HOME:-$HOME/.local/share}/translate-vlc"

# Keep other add-on interfaces the user has turned on in VLC's settings.
extra() {
    local own
    own=$(sed -n 's/^extraintf=//p' "$1" 2>/dev/null | tail -1 | tr ':' '\n' | grep -vxE 'aisubs|' | paste -sd:)
    echo "aisubs${own:+:$own}"
}

real=
while read -r v; do
    [ "$(readlink -f "$v")" = "$(readlink -f "$0")" ] || { real=$v; break; }
done < <(type -ap vlc; [ -x /snap/bin/vlc ] && echo /snap/bin/vlc)
[ -n "$real" ] || { echo "VLC is not installed" >&2; exit 1; }

case $real in
/snap/*)
    plugins="${TRANSLATE_VLC_PLUGINS:-$HOME/snap/vlc/common/translate-vlc/plugins}"
    wrapper=/snap/vlc/current/usr/bin/vlc-snap-wrapper.sh
    [ -e "$plugins/libaisubs_plugin.so" ] && grep -q '^unset VLC_PLUGIN_PATH' "$wrapper" 2>/dev/null || exec "$real" "$@"
    # The snap's start script clears VLC_PLUGIN_PATH. Run that same script, read
    # fresh each time so VLC updates keep working, without that one line.
    export VLC_PLUGIN_PATH="$plugins"
    exec snap run --shell vlc.vlc -c '
export VLC_PLUGIN_PATH='"'$plugins'"'
[ -n "$TRANSLATE_VLC_HOME" ] && export HOME="$TRANSLATE_VLC_HOME"
eval "$(sed "/^unset VLC_PLUGIN_PATH/d" "$SNAP/usr/bin/vlc-snap-wrapper.sh")"
' vlc --extraintf "$(extra "$HOME/snap/vlc/common/vlcrc")" "$@" ;;
*)
    plugins="${TRANSLATE_VLC_PLUGINS:-$DATA/plugins}"
    [ -e "$plugins/libaisubs_plugin.so" ] || exec "$real" "$@"
    export VLC_PLUGIN_PATH="$plugins${VLC_PLUGIN_PATH:+:$VLC_PLUGIN_PATH}"
    exec "$real" --extraintf "$(extra "${XDG_CONFIG_HOME:-$HOME/.config}/vlc/vlcrc")" "$@" ;;
esac
