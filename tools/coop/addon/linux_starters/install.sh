#!/usr/bin/env sh
# Install TotK Recomp Multiplayer on Linux (MIT).
# Usage: ./install.sh [path/to/TotK-Setup-0.6.0-rc2-x86_64-pgo.AppImage] [--cli] [--install DIR] [--remove]
set -eu
here=$(cd "$(dirname "$0")" && pwd)

appimage=""
if [ $# -gt 0 ] && [ "${1#-}" = "$1" ] && [ -f "$1" ]; then
    appimage=$1
    shift
fi

find_appimage() {
    for dir in "$here" "$HOME/Downloads" "$HOME/Applications" "$HOME"; do
        [ -d "$dir" ] || continue
        for f in "$dir"/TotK-Setup-0.6.0-rc2-*.AppImage "$dir"/TotK-Setup-*.AppImage; do
            if [ -f "$f" ]; then
                printf '%s\n' "$f"
                return 0
            fi
        done
    done
    return 1
}

upstream=""
if [ -z "$appimage" ] && [ -f "$here/upstream.txt" ]; then
    saved=$(head -n 1 "$here/upstream.txt" | tr -d '\r')
    if [ -d "$saved" ] && [ -x "$saved/python/bin/python3" ]; then
        upstream="$saved"
    elif [ -f "$saved" ]; then
        appimage="$saved"
    fi
fi

if [ -z "$upstream" ]; then
    if [ -z "$appimage" ]; then
        appimage=$(find_appimage || true)
    fi
    if [ -z "$appimage" ]; then
        echo "TotK-Setup-0.6.0-rc2 AppImage not found." >&2
        echo "Download TotK-Setup-0.6.0-rc2-x86_64-pgo.AppImage from valentderah/totk-pc-recomp v0.6.0-rc2 and run:" >&2
        echo "  ./install.sh /path/to/TotK-Setup-0.6.0-rc2-x86_64-pgo.AppImage" >&2
        exit 1
    fi
    appimage=$(cd "$(dirname "$appimage")" && pwd)/$(basename "$appimage")
    chmod +x "$appimage" 2>/dev/null || true
    extract_dir="$here/.upstream-setup"
    stamp="$extract_dir/.source"
    sig=$(stat -c '%s:%Y' "$appimage" 2>/dev/null || wc -c < "$appimage")
    if [ ! -x "$extract_dir/python/bin/python3" ] || [ ! -f "$stamp" ] || [ "$(cat "$stamp")" != "$appimage:$sig" ]; then
        echo "Unpacking $appimage ..."
        rm -rf "$extract_dir" "$here/squashfs-root"
        (cd "$here" && "$appimage" --appimage-extract >/dev/null)
        mv "$here/squashfs-root" "$extract_dir"
        printf '%s\n' "$appimage:$sig" > "$stamp"
    fi
    upstream="$extract_dir"
    printf '%s\n' "$upstream" > "$here/upstream.txt"
fi

exec "$upstream/python/bin/python3" -I "$here/payload/addon/addon_install.py" --upstream "$upstream" "$@"
