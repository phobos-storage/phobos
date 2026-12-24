#!/bin/bash -e
#
# Entry point of the single-machine phobos + lustre HSM flows: runs the
# flow script named by FLOW, which sets the machine up and runs its
# test suite:
#
#   - acceptance (default): the dir-backend smoke tests
#   - stanford: the production use-case suite (tape-only, tag-routed,
#     four copytools behind the coordinatool)
#
# Usage: phobos-hsm-local.sh [phobos_repository]    (default: current directory)

HARNESS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"

case "${FLOW:-acceptance}" in
    acceptance)
        exec "$HARNESS_DIR/phobos-hsm-acceptance.sh" "$@"
        ;;
    stanford)
        exec "$HARNESS_DIR/phobos-hsm-stanford.sh" "$@"
        ;;
    *)
        echo "error: unknown FLOW '$FLOW' (acceptance or stanford)" >&2
        exit 1
        ;;
esac
