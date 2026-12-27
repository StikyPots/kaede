#!/usr/bin/env bash
# Builds Kaede and installs it for you only, next to a normal Xournal++.
#   ./install-kaede.sh            build and install (again: update)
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

if command -v pacman >/dev/null; then
    deps=(base-devel cmake ninja gettext help2man gtk3 gtksourceview4 poppler-glib portaudio libsndfile lua libxml2 libzip librsvg qpdf tinyxml2)
    if [ -n "$(pacman -T "${deps[@]}" || true)" ]; then
        say "Installing what the build needs"
        sudo pacman -S --needed "${deps[@]}"
    fi
fi

say "Building (a few minutes the first time)"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" >/dev/null
cmake --build build
say "Installing"
cmake --install build >/dev/null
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
