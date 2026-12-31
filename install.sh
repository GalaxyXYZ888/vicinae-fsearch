#!/usr/bin/env bash
# Builds the patched FSearch and the Vicinae extension, and installs both for the current user.
#   ./install.sh             everything
#   ./install.sh fsearch     only FSearch
#   ./install.sh extension   only the extension
#   ./install.sh thunar      folder sizes in Thunar's Size column (asks for your sudo password)
#   ./install.sh uninstall   remove everything (keeps your FSearch settings and index)
set -euo pipefail

here=$(dirname "$(readlink -f "$0")")
version=0.3.3
sha256=ac63231d6ce5eeee3b6603220c5bedefd046fd4b436009308a42c7858cf1f605

app_id=io.github.cboxdoerfer.FSearch
data="${XDG_DATA_HOME:-$HOME/.local/share}"
target="$HOME/.local/lib/vicinae-fsearch"   # the extension looks for start.sh here
desktop_file="$data/applications/$app_id.desktop"
icon_file="$data/icons/hicolor/scalable/apps/$app_id.svg"
extension="$data/vicinae/extensions/fsearch"
thunar_plugin="$(pkg-config --variable=extensionsdir thunarx-3 2>/dev/null || echo /usr/lib/thunarx-3)/fsearch-sizes.so"

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

need() {
    local missing=()
    for tool in "$@"; do command -v "$tool" >/dev/null || missing+=("$tool"); done
    if ((${#missing[@]})); then
        echo "Missing: ${missing[*]}. See the README for the packages." >&2
        exit 1
    fi
}

quietly() { "$@" >"$work/log" 2>&1 || { tail -30 "$work/log" >&2; exit 1; }; }

install_fsearch() {
    need curl patch meson ninja cc pkg-config msgfmt
    echo "Building FSearch $version..."
    curl -fsSL -o "$work/src.tar.gz" "https://github.com/cboxdoerfer/fsearch/archive/refs/tags/$version.tar.gz"
    echo "$sha256  $work/src.tar.gz" | sha256sum -c --quiet
    tar xf "$work/src.tar.gz" -C "$work"
    cd "$work/fsearch-$version"
    patch -p1 -s < "$here/patches/fsearch-$version.patch"
    quietly meson setup build --prefix=/usr --buildtype=release
    quietly ninja -C build

    install -Dm755 build/src/fsearch "$target/fsearch.new"
    mv "$target/fsearch.new" "$target/fsearch"   # works while the old one is running

    # start.sh rebuilds from these copies when a library update breaks the binary
    if [[ $here != "$target" ]]; then
        install -Dm755 -t "$target" "$here/install.sh" "$here/start.sh"
        install -Dm644 -t "$target/patches" "$here/patches/fsearch-$version.patch"
    fi

    # The app icon opens the window of this build instead of the packaged one
    mkdir -p "$(dirname "$desktop_file")"
    sed -E "s|^Exec=.*|Exec=\"$target/start.sh\" --window|; /^TryExec=/d; /^DBusActivatable=/d" \
        "build/data/$app_id.desktop" > "$desktop_file"
    install -Dm644 "$(find data -name "$app_id.svg" | head -1)" "$icon_file"
    echo "FSearch installed in $target"
}

install_extension() {
    need npm
    echo "Building the Vicinae extension..."
    cp -r "$here/extension" "$work/extension"
    cd "$work/extension"
    quietly npm ci --no-audit --no-fund
    quietly npx --no-install vici build -o "$extension"
    echo "Extension installed in $extension"
}

install_thunar() {
    need cc pkg-config
    if ! pkg-config --atleast-version=4.20 thunarx-3 || pkg-config --atleast-version=4.21 thunarx-3; then
        echo "The plugin is written for Thunar 4.20, you have $(pkg-config --modversion thunarx-3 || echo none)." >&2
        exit 1
    fi
    echo "Building the Thunar plugin..."
    # shellcheck disable=SC2046
    quietly cc -shared -fPIC -O2 -Wall -o "$work/fsearch-sizes.so" "$here/thunar/fsearch-sizes.c" \
        $(pkg-config --cflags --libs thunarx-3 gtk+-3.0)
    # Thunar only loads plugins from its own folder
    sudo install -m755 "$work/fsearch-sizes.so" "$thunar_plugin"
    echo "Plugin installed. Close Thunar with 'thunar -q' and open it again."
}

uninstall() {
    pkill -f "^$target/fsearch( |$)" || true
    rm -rf "$target" "$extension"
    rm -f "$desktop_file" "$icon_file"
    if [[ -e $thunar_plugin ]]; then sudo rm "$thunar_plugin"; fi
    echo "Removed. Take start.sh out of your autostart too."
}

case "${1:-all}" in
    all) install_fsearch; install_extension ;;
    fsearch) install_fsearch ;;
    extension) install_extension ;;
    thunar) install_thunar ;;
    uninstall) uninstall ;;
    *) sed -n '2,7p' "$0" | cut -c3-; exit 1 ;;
esac
