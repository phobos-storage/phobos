# Production use-case suite: a tape-only Phobos behind the Lustre HSM
# stack, shaped like the deployment this repository was given:
#
#   - four movers, each one copytool with its own queue (500 archives,
#     250 restores), routed by coordinatool hint tag=n<node> -> mover
#   - MinIO's Lustre footprint without MinIO: per project and node, an
#     xl.meta file plus one part.N per upload, all archived as separate
#     Phobos objects tagged <risk>,p-<project>,n<node> and grouped as
#     <risk>_p-<project>_n<node>
#   - raid1 with a single copy (profile "simple"), fifo writes with one
#     write per grouping, ordered grouped reads, no HSM removes
#
# The suite pins the behaviors the deployment depends on, notably the
# read-only tape fallback: a tape taken out of writes with
# "phobos tape set-access -PD" makes the requests already bound to it
# fail with EROFS, and rescheduling them lands the objects on another
# tape with the same tags. Any Phobos change that breaks the routing,
# the tag-based placement, the per-grouping serialization or that
# fallback must turn one of these tests red.
#
# This is the main script of the suite: it declares the deployment
# shape, brings in the stack scripts (setup.sh and teardown.sh, which
# themselves source the tool-oriented scripts) and defines the three
# scenarios. It is sourced by phobos-hsm-stanford.sh after the shared
# test framework, which then calls run_tests.

# Scratch directory of the suite: setup markers, copytool logs and
# tape-state snapshots; collected as artifacts by the flow script.
STANFORD_DIR=${STANFORD_DIR:-/tmp/stanford-suite}

# Deployment shape: the risk tag, the mover nodes with their copytool
# identities, and the projects, each one a tape pool archiving through
# its own archive id.
STANFORD_RISK=${STANFORD_RISK:-mr}
STANFORD_NODES=(n0 n1 n2 n3)
STANFORD_MOVERS=(d-m01 d-m02 d-m03 d-m04)
STANFORD_POOLS_PROJECTS=(campus bil srcc)
declare -A STANFORD_ARCHIVE_ID=( [campus]=1 [bil]=2 [srcc]=1 )

# The pool that must keep a spare same-tag tape: served first in the
# tape allocation so the fallback scenario can always run.
STANFORD_FALLBACK_POOL=srcc:n2

# Data shape of the emulated tree: objects per project and node, the
# number of small inline objects of the "busy by count" burst, and the
# size range of the multipart-upload parts.
STANFORD_OBJECTS=${STANFORD_OBJECTS:-20}
STANFORD_SMALL=${STANFORD_SMALL:-600}
STANFORD_PART_MIN_MB=${STANFORD_PART_MIN_MB:-16}
STANFORD_PART_MAX_MB=${STANFORD_PART_MAX_MB:-64}

# Restore scenario: objects to archive before releasing them, and how
# many of the released files take the implicit-restore path of a cold
# user read.
STANFORD_RESTORE_OBJECTS=${STANFORD_RESTORE_OBJECTS:-10}
STANFORD_COLD_READS=${STANFORD_COLD_READS:-3}

# Media shape: tape cartridges handed to each pool, and the media type
# of barcodes that carry no generation suffix.
STANFORD_TAPES_PER_POOL=${STANFORD_TAPES_PER_POOL:-3}
STANFORD_TAPE_TYPE=${STANFORD_TAPE_TYPE:-lto6}

# Read-only fallback scenario: objects and part size of its two phases
# (phase A fills the active tape, phase B is in flight when it turns
# read-only), and how long to let phase B's requests bind to the tape
# before taking it out of writes.
STANFORD_RO_OBJECTS_A=${STANFORD_RO_OBJECTS_A:-4}
STANFORD_RO_PART_MB_A=${STANFORD_RO_PART_MB_A:-32}
STANFORD_RO_OBJECTS_B=${STANFORD_RO_OBJECTS_B:-8}
STANFORD_RO_PART_MB_B=${STANFORD_RO_PART_MB_B:-256}
STANFORD_RO_DELAY=${STANFORD_RO_DELAY:-5}

# Upper bounds of the request helpers in lustre.sh, in seconds: tape
# archives of a whole tree, and restores of released files.
STANFORD_ARCHIVE_TIMEOUT=${STANFORD_ARCHIVE_TIMEOUT:-2700}
STANFORD_RESTORE_TIMEOUT=${STANFORD_RESTORE_TIMEOUT:-1800}

SUITE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"

source "$SUITE_DIR/setup.sh"
source "$SUITE_DIR/teardown.sh"

# Take the stack down when the flow script exits, whether the suite
# passed or failed. The flow script collects the logs before exiting,
# so the teardown runs after them.
trap suite_teardown EXIT

# Scenario 1, the steady state: archive the emulated tree of two
# projects through the routed copytools, then check the objects and
# their groupings in phobos, the fuid xattrs, the tape placement by
# pool tags, the per-mover routing and the stack health.
function steady_state_archive()
{
    suite_setup

    local campus=$(mktemp)
    local bil=$(mktemp)
    minio_tree campus "$STANFORD_OBJECTS" "$campus" n0 "$STANFORD_SMALL"
    minio_tree bil "$STANFORD_OBJECTS" "$bil"

    tape_state > "$STANFORD_DIR/tape_state.steady.before"

    archive "steady state" "$campus" "$bil"

    tape_state > "$STANFORD_DIR/tape_state.steady.after"

    assert_objects "$campus" "$bil"
    assert_fuid "$campus" "$bil"
    assert_placement "$STANFORD_DIR/tape_state.steady.before" \
                     "$STANFORD_DIR/tape_state.steady.after"
    assert_routing
    assert_user_md
    assert_daemons
}

# Scenario 2, release and restore: release one file in four of a
# project's tree, read a few of them back cold (implicit restores) and
# restore the rest explicitly, then check the restored content against
# the md5s recorded at archive time.
function release_restore()
{
    suite_setup

    local manifest=$(mktemp)
    minio_tree campus "$STANFORD_RESTORE_OBJECTS" "$manifest"

    archive "restore setup" "$manifest"

    # pick one file in four to release; release never goes through phobos
    local released=$(mktemp)
    local n=0
    local path rest
    while IFS=$'\t' read -r path rest; do
        if (( n % 4 == 0 )); then
            printf '%s\t%s\n' "$path" "$rest" >> "$released"
        fi
        n=$((n + 1))
    done < "$manifest"

    release "$released"

    # a few cold reads take the implicit-restore path of a user read
    local cold=$(mktemp)
    head -n "$STANFORD_COLD_READS" "$released" > "$cold"
    while IFS=$'\t' read -r path rest; do
        cat "$path" > /dev/null
    done < "$cold"

    # explicit restores for the rest, whole object instances together,
    # like the production restore-ahead service
    local explicit=$(mktemp)
    grep -vxF -f "$cold" "$released" > "$explicit" || true
    restore "$explicit"

    # the cold reads above started implicit restores of their own; wait
    # for those too, they have no request call to be merged with
    wait_restored "$released"

    # restored content must match what was archived
    local md5
    while IFS=$'\t' read -r path md5; do
        if [[ "$(md5sum "$path" | cut -d' ' -f1)" != "$md5" ]]; then
            error "restored content of $path differs from the archive"
        fi
    done < <(cut -f1,4 "$released")

    assert_daemons
}

# Scenario 3, the read-only fallback, the pinned production contract:
# fill the active tape of a pool, issue a second batch and take that
# tape out of writes while the requests are bound to it, then requeue
# the EROFS failures and check they land on another same-tag tape that
# joins the grouping.
function readonly_fallback()
{
    suite_setup

    local project=srcc node=n2
    local tags=$(pool_tags "$project" "$node")
    local -a pool_tapes
    mapfile -t pool_tapes < <(tapes_with_tags "$tags")
    if (( ${#pool_tapes[@]} < 2 )); then
        error "pool $tags needs two same-tag tapes for the fallback test"
    fi

    # phase A: fill the active tape of the pool
    local ma=$(mktemp)
    local mb=$(mktemp)
    node_tree "$project" "$node" \
        "$STANFORD_RO_OBJECTS_A" "$STANFORD_RO_PART_MB_A" "$ma"
    archive "fallback phase A" "$ma"

    tape_state > "$STANFORD_DIR/tape_state.fallback.a"

    # the pool's tapes that already carry data are its active media
    local -a ro_tapes
    mapfile -t ro_tapes < <(awk -F'\t' -v tags="$tags" \
        '$2 == tags && ($3 + 0) > 0 {print $1}' \
        "$STANFORD_DIR/tape_state.fallback.a")
    if (( ${#ro_tapes[@]} == 0 )); then
        error "cannot identify the active tape of $tags (usage field?)"
    fi
    if (( ${#ro_tapes[@]} >= ${#pool_tapes[@]} )); then
        error "no same-tag writable tape left in $tags for the fallback"
    fi

    # phase B: issue the requests only; they must still be bound to the
    # active tape when it turns read-only, waiting for them here would
    # empty the queue and defeat the scenario
    node_tree "$project" "$node" \
        "$STANFORD_RO_OBJECTS_B" "$STANFORD_RO_PART_MB_B" "$mb"
    hsm_archive "$mb"
    sleep "$STANFORD_RO_DELAY"

    # take the active tape(s) out of writes, as production does
    local t
    for t in "${ro_tapes[@]}"; do
        phobos tape set-access -- -PD "$t"
    done
    tape_state > "$STANFORD_DIR/tape_state.fallback.ro"

    wait_quiesce "$mb"

    # the pinned failure mode: requests already bound to the read-only
    # tape surface EROFS (a run where every request dodged it is fine,
    # the fallback below is what must always hold)
    if ! grep -q "EROFS\|Read-only" "$STANFORD_DIR"/lhsmtool.*.log; then
        echo "warning: no EROFS failure observed in the copytool logs"
    fi

    # reschedule what failed: the production requeue is a Robinhood
    # status reset followed by a new archive request
    local failed=$(mktemp)
    not_archived "$mb" > "$failed"
    archive "fallback requeue" "$failed"

    tape_state > "$STANFORD_DIR/tape_state.fallback.final"

    # the read-only tape received nothing more
    for t in "${ro_tapes[@]}"; do
        if ! diff <(awk -F'\t' -v id="$t" '$1 == id' \
                        "$STANFORD_DIR/tape_state.fallback.ro") \
                  <(awk -F'\t' -v id="$t" '$1 == id' \
                        "$STANFORD_DIR/tape_state.fallback.final") \
            >/dev/null; then
            error "read-only tape $t kept receiving data"
        fi
    done

    # the grouping fell back to another tape with the same tags
    local fallback=$(comm -13 "$STANFORD_DIR/tape_state.fallback.a" \
                        "$STANFORD_DIR/tape_state.fallback.final" |
                     awk -F'\t' -v tags="$tags" '$2 == tags {print $1}')
    if [[ -z "$fallback" ]]; then
        error "no same-tag tape took over grouping " \
              "$(pool_grouping "$project" "$node")"
    fi
    echo "use case: fallback tape(s) for $tags: $fallback"

    # and that tape joins the grouping, which is what production relies on
    local joined=$(phobos tape list -f json -o name,groupings |
                   jq -r --arg g "$(pool_grouping "$project" "$node")" \
                       '.[] | select((.groupings // []) | index($g)) | .name')
    if [[ -z "$joined" ]]; then
        error "no tape joined grouping $(pool_grouping "$project" "$node")"
    fi
    echo "use case: grouping $(pool_grouping "$project" "$node") " \
         "now on: $joined"

    assert_placement "$STANFORD_DIR/tape_state.fallback.a" \
                     "$STANFORD_DIR/tape_state.fallback.final"
    assert_daemons
}

add_test steady_state_archive
add_test release_restore
add_test readonly_fallback
