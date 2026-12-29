#!/bin/bash
# Run on the host. Only the clone gets the test files.
set -eu
: "${GUEST:?Set GUEST to a running clone of macbase}"
if [[ $GUEST == macbase ]]; then
    echo "Use a clone, leave macbase clean." >&2
    exit 1
fi

case ${1:-} in
    assistant)
        # Brackets keep the shell running this command out of the matches.
        exec limactl shell --workdir / "$GUEST" /bin/bash -c '
            if [[ $(stat -f %Su /dev/console) == root ]]; then
                echo "No user is logged in at the guest console yet. Wait for the desktop." >&2
                exit 1
            fi
            pattern="[M]acOS/Setup Assistant"
            if pgrep -f "$pattern" >/dev/null; then
                pkill -f "$pattern" || exit 1
                sleep 1
                if pgrep -f "$pattern" >/dev/null; then
                    echo "Setup Assistant is still running" >&2
                    exit 1
                fi
            fi'
        ;;
    shot)
        exec limactl screenshot "$GUEST" --output "${2:?Give a PNG path}"
        ;;
    sh)
        exec limactl shell --workdir / "$GUEST" /bin/bash -c "${2:?Give a guest command}"
        ;;
    start|rl|quit|hashes)
        exec limactl shell --workdir / "$GUEST" /bin/bash /Users/Shared/share/tools/lab.sh "$@"
        ;;
    *)
        echo "Use assistant, shot, sh, start, rl, quit or hashes." >&2
        exit 2
        ;;
esac
