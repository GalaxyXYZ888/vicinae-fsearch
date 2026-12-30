#!/usr/bin/env bash
# Starts the patched FSearch in the background, without a window.
#   start.sh                            at login, and from the Vicinae extension when FSearch is not running
#   start.sh --window [--search=text]   the same, then open its window (app icon, Vicinae)
here=$(dirname "$(readlink -f "$0")")
bin="$HOME/.local/lib/vicinae-fsearch/fsearch"
log="${XDG_STATE_HOME:-$HOME/.local/state}/vicinae-fsearch.log"
mkdir -p "$(dirname "$log")"

notify() { command -v notify-send >/dev/null && notify-send -a FSearch "$@"; }
on_bus() { busctl --user --auto-start=no status io.github.cboxdoerfer.FSearch >/dev/null 2>&1; }

start() {
    exec 9>"${XDG_RUNTIME_DIR:-/tmp}/fsearch-start.lock"
    flock -n 9 || return 0
    if on_bus; then
        # Running, or still saving its index while it quits: then it is gone in a few seconds
        sleep 2
        on_bus && return 0
    fi
    for _ in {1..60}; do pgrep -x -u "$UID" fsearch >/dev/null || break; sleep 0.5; done

    # A system update can replace a library the binary was linked to (usually icu): rebuild once.
    if [[ ! -x $bin ]] || ldd "$bin" 2>/dev/null | grep -q 'not found'; then
        notify "FSearch" "Rebuilding after a system update, a few seconds"
        if ! "$here/install.sh" fsearch >"$log" 2>&1; then
            notify -u critical "FSearch" "The rebuild failed, see $log"
            return 1
        fi
    fi

    setsid -f "$bin" --background >"$log" 2>&1 9>&-
    for _ in {1..50}; do on_bus && return 0; sleep 0.1; done
    return 1
}

if [[ $1 != --window ]] || ! on_bus; then start || exit 1; fi
exec 9>&-
if [[ $1 == --window ]]; then
    shift
    exec "$bin" "$@"
fi
