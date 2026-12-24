# Teardown side of the use-case suite: takes the stack down at the end
# of the run, after the flow script has collected the logs. Everything
# is best effort, the suite result is already decided at this point.
# Sourced by test.sh, which hooks suite_teardown on exit.

SUITE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"

source "$SUITE_DIR/coordinatool.sh"
source "$SUITE_DIR/copytool.sh"

# Stop the copytools, the coordinatool, phobosd and the tape library
# controller. The database and the scratch directory are left in place
# for post-mortem inspection.
# Args: none
function suite_teardown()
{
    stop_copytools
    stop_coordinatool
    systemctl stop phobosd || true
    systemctl stop phobos_tlc || true
}
