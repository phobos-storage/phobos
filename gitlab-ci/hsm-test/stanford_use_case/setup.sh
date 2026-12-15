# Setup side of the use-case suite. Sources the tool-oriented scripts
# and defines suite_setup(), which brings the whole stack up (phobos
# database, tape library controller, phobosd, media, coordinatool and
# the copytools), and assert_daemons(), the stack health check.
# Sourced by test.sh.

SUITE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"

source "$SUITE_DIR/minio.sh"
source "$SUITE_DIR/lustre.sh"
source "$SUITE_DIR/phobos.sh"
source "$SUITE_DIR/coordinatool.sh"
source "$SUITE_DIR/copytool.sh"

# Bring the stack up, or make sure it still is: the first call creates
# the database, starts the daemons and the copytools and declares the
# media; later calls only check the stack is alive. Idempotent through
# the ready marker, so every scenario can call it at its start.
# Args: none; errors out naming the missing component if the stack died
function suite_setup()
{
    if [[ -f "$STANFORD_DIR/ready" ]]; then
        assert_daemons
        return 0
    fi
    mkdir -p "$STANFORD_DIR"

    rpm -q phobos lhsmtool_phobos coordinatool-phobos ltfs || true

    sudo -u postgres phobos_db drop_db -d phobos -u phobos 2>/dev/null || true
    sudo -u postgres phobos_db setup_db -s -p phobos -u phobos -d phobos

    start_tlc
    systemctl start phobosd

    setup_media

    start_coordinatool
    start_copytools

    touch "$STANFORD_DIR/ready"
}

# Check that every component the stack is made of is still running:
# phobosd, the tape library controller, the coordinatool service and
# one copytool per mover.
# Args: none; errors out naming the missing component
function assert_daemons()
{
    pgrep -x phobosd >/dev/null || error "phobosd is not running"
    pgrep -x phobos_tlc >/dev/null || error "phobos_tlc is not running"

    local n=$(pgrep -xc lhsmtool_phobos || true)
    if (( n < ${#STANFORD_MOVERS[@]} )); then
        error "only $n copytool(s) of ${#STANFORD_MOVERS[@]} still running"
    fi

    systemctl is-active --quiet coordinatool-phobos@mnt-lustre ||
        error "coordinatool-phobos@mnt-lustre is not running"
}
