#!/bin/bash
# Run inside a fresh guest through vm.sh.
set -euo pipefail
share=/Users/Shared/share
python=$share/python/bin/python3
lab=$HOME/lab

case $1 in
    start)
        mkdir "$lab"
        cd "$lab"
        app=$lab/RecompLauncher.app
        mkdir disk
        hdiutil attach -nobrowse -quiet -mountpoint "$lab/disk" "$share"/RecompLauncher*.dmg
        trap 'hdiutil detach -quiet "$lab/disk"' EXIT
        cp -R disk/RecompLauncher.app "$app"
        hdiutil detach -quiet "$lab/disk"
        trap - EXIT

        nohup "$python" "$share/tools/standin_site.py" "$share/releases" \
            </dev/null >site.log 2>&1 &
        site=$!
        api=http://127.0.0.1:47820
        curl -fsS --retry 4 --retry-connrefused "$api/pc-catalog.json" >/dev/null
        kill -0 "$site"
        /usr/bin/xattr -dr com.apple.quarantine "$app"
        exec "$python" "$share/tools/rlctl.py" start state "$app/Contents/MacOS/recomplauncher" \
            --api "$api" --library "$lab/library" --home "$HOME" \
            --env XBE_MUTE=1 --env XBE_VIRTUAL_PAD=pad.txt
        ;;
    rl)
        cd "$lab"
        command=${2:?Give an rlctl command}
        shift 2
        exec "$python" "$share/tools/rlctl.py" "$command" state "$@"
        ;;
esac

case ${2:-} in
    bustinout) game=SimsBustinOut ;;
    urbz) game=Urbz ;;
    *) echo "Give bustinout or urbz." >&2; exit 2 ;;
esac
cd "$lab/library/local-$2-recomp/recompdata"
if [[ $1 == hashes ]]; then
    saves=$(find hdd/E -type f -exec shasum -a 256 {} + | LC_ALL=C sort)
    [[ -n $saves ]] || { echo "No save files" >&2; exit 1; }
    printf '%s\n' "$saves"
    exec shasum -a 256 settings.toml
fi

sequence=$(date +%s)
pad() {
    sequence=$((sequence + 1))
    printf 'seq=%s buttons=%s\n' "$sequence" "$1" >pad.new
    mv pad.new pad.txt
}

tap() {
    pad "$1"
    sleep "${2:-0.15}"
    pad ""
    sleep 0.35
}

pattern="/Contents/MacOS/$game([[:space:]]|$)"
pgrep -f "$pattern" >/dev/null || { echo "$game is not running" >&2; exit 1; }
tap leftstick,rightstick 1.4
tap dpright
tap a
for attempt in {1..20}; do
    pgrep -f "$pattern" >/dev/null || exit 0
    sleep 0.5
done
echo "$game is still running after the quit prompt" >&2
exit 1
