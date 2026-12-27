#!/usr/bin/env bash
# Installs Kaede for you only, next to a normal Xournal++.
#   ./install-kaede.sh            install or update: downloads this version if GitHub has built it, else builds it here
#   ./install-kaede.sh --build    build it here in any case
#   ./install-kaede.sh --remove   remove it; your notes and settings stay
set -euo pipefail
cd "$(dirname "$(readlink -f "$0")")"
PREFIX="$HOME/.local/opt/kaede"
DATA="${XDG_DATA_HOME:-$HOME/.local/share}"
ID=io.github.stikypots.kaede
say() { printf '\033[1;33m==>\033[0m %s\n' "$*"; }

if [ "${1:-}" = --remove ]; then
    rm -rf "$PREFIX"
    rm -f "$HOME/.local/bin/kaede" "$DATA/applications/$ID.desktop" "$DATA/icons/hicolor/scalable/apps/$ID.svg"
    say "Removed. Notes and ~/.config/kaede are untouched"
    exit
fi

libs=(gtk3 gtksourceview4 poppler-glib portaudio libsndfile lua libxml2 libzip librsvg qpdf tinyxml2)
need() {
    if command -v pacman >/dev/null && [ -n "$(pacman -T "$@" || true)" ]; then
        say "Installing what Kaede needs"
        sudo pacman -S --needed "$@"
    fi
}

# The version made by .github/workflows/kaede.yml for exactly this commit
download() {
    command -v pacman >/dev/null && [ "$(uname -m)" = x86_64 ] || return 1
    [ -z "$(git status --porcelain --untracked-files=no)" ] || { say "You changed the code, so it has to be built here"; return 1; }
    local commit url tmp
    commit=$(git rev-parse HEAD)
    url="https://github.com/${KAEDE_REPO:-StikyPots/kaede}/releases/download/kaede-builds/kaede-$commit.tar.gz"
    tmp=$(mktemp -d)
    if ! curl -fsL --retry 2 -o "$tmp/kaede.tar.gz" "$url"; then
        rm -rf "$tmp"
        say "GitHub has no ready-made build of this version (it takes a few minutes after an update)"
        return 1
    fi
    need "${libs[@]}"
    tar -xzf "$tmp/kaede.tar.gz" -C "$tmp"
    # Built with the newest Arch: on a system that is behind, some libraries may not match
    if ldd "$tmp/kaede/bin/xournalpp" 2>&1 | grep -q "not found"; then
        rm -rf "$tmp"
        say "The ready-made build needs newer libraries than yours (sudo pacman -Syu would fix that)"
        return 1
    fi
    mkdir -p "$(dirname "$PREFIX")"
    rm -rf "$PREFIX"
    mv "$tmp/kaede" "$PREFIX"
    rm -rf "$tmp"
    say "Downloaded, nothing to build"
}

if [ "${1:-}" = --build ] || ! download; then
    need base-devel cmake ninja gettext help2man "${libs[@]}"
    say "Building here (Ctrl+C to stop and try again later)"
    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG" \
        -DCMAKE_INSTALL_PREFIX="$PREFIX" >/dev/null
    cmake --build build
    say "Installing"
    cmake --install build >/dev/null
fi
mkdir -p "$HOME/.local/bin" "$DATA/applications" "$DATA/icons/hicolor/scalable/apps"
ln -sf "$PREFIX/bin/xournalpp" "$HOME/.local/bin/kaede"
cp kaede/kaede.svg "$DATA/icons/hicolor/scalable/apps/$ID.svg"
cat > "$DATA/applications/$ID.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Kaede
GenericName=Handwritten notes
Comment=Handwritten notes in a folder, with PDF annotation
Exec="$PREFIX/bin/xournalpp" %f
Icon=$ID
StartupWMClass=$ID
Terminal=false
MimeType=application/x-xopp;application/x-xoj;application/pdf;text/markdown;
Categories=Office;GTK;
EOF
if command -v update-desktop-database >/dev/null; then update-desktop-database -q "$DATA/applications" || true; fi
say "Done. Start it with 'kaede', or from your launcher"
