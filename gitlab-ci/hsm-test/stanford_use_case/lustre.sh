# Lustre HSM operations of the suite. The archive, restore and release
# helpers each issue the requests and wait for their completion in one
# call, bounded by the timeout knobs declared in test.sh; the polling
# itself lives in the shared wait_until routine. hsm_archive issues
# archive requests without waiting: the read-only fallback scenario
# needs requests still in flight when the tape turns read-only, so it
# cannot use the waiting variant. Sourced by setup.sh.

# Issue one archive request per manifest entry, carrying the entry's
# archive id and hints, and return without waiting for completion.
# Args: one or more manifests
function hsm_archive()
{
    local m
    for m in "$@"; do
        local path aid hints md5
        while IFS=$'\t' read -r path aid hints md5; do
            if [[ -n "$aid" ]]; then
                lfs hsm_archive --archive "$aid" --data "$hints" "$path"
            else
                lfs hsm_archive --data "$hints" "$path"
            fi
        done < "$m"
    done
}

# Archive every entry of the manifests and wait until all of them are
# archived. Errors out with the list of pending files and the
# coordinator request dump when the archive timeout is exceeded.
# Args: $1 label naming the phase in the diagnostics,
#       $2... the manifests
function archive()
{
    local label=$1
    shift

    hsm_archive "$@"

    wait_until "$label" "$STANFORD_ARCHIVE_TIMEOUT" not_archived "$@"
}

# Wait until no manifest entry is pending anymore, as reported by the
# checker function: not_archived for archives, not_released for
# releases, still_released for restores. Polls every few seconds and
# errors out with the pending list and the coordinator request dump
# when the timeout is exceeded.
# Args: $1 label naming the phase in the diagnostics, $2 timeout in
#       seconds, $3 the checker function, $4... the manifests
function wait_until()
{
    local label=$1 timeout=$2 checker=$3
    shift 3

    local deadline=$(( $(date +%s) + timeout ))
    local pending=()
    while :; do
        mapfile -t pending < <("$checker" "$@")
        if (( ${#pending[@]} == 0 )); then
            return 0
        fi
        if (( $(date +%s) >= deadline )); then
            break
        fi
        sleep 5
    done

    echo "$label: ${#pending[@]} file(s) still pending:" >&2
    printf '  %s\n' "${pending[@]:0:10}" >&2
    lctl get_param mdt.*.hsm.actions >&2 || true
    error "$label: not complete within ${timeout}s"
}

# Restore every entry of the manifests, one hsm_restore request per
# entry, and wait until none of them is still released.
# Args: one or more manifests
function restore()
{
    local m
    for m in "$@"; do
        local path rest
        while IFS=$'\t' read -r path rest; do
            lfs hsm_restore "$path"
        done < "$m"
    done

    wait_restored "$@"
}

# Wait until no entry of the manifests is still released. Used on its
# own for restores started implicitly by cold reads, which have no
# request call to be merged with.
# Args: one or more manifests
function wait_restored()
{
    wait_until "restore" "$STANFORD_RESTORE_TIMEOUT" still_released "$@"
}

# Release every entry of the manifest, one hsm_release request per
# entry (release never goes through phobos), and wait until all of
# them are released.
# Args: $1 manifest
function release()
{
    local path rest
    while IFS=$'\t' read -r path rest; do
        lfs hsm_release "$path"
    done < "$1"

    wait_until "release" 300 not_released "$1"
}

# Echo the manifest entries that are not archived yet: the pending set
# of the archive helpers, also used by the fallback scenario to build
# its requeue list.
# Args: one or more manifests; stdout: the pending entries
function not_archived()
{
    local m
    for m in "$@"; do
        local path rest
        while IFS=$'\t' read -r path rest; do
            if ! lfs hsm_state "$path" 2>/dev/null | grep -q archived; then
                printf '%s\t%s\n' "$path" "$rest"
            fi
        done < "$m"
    done
}

# Echo the manifest entries that are not released yet: the pending set
# of the release helper.
# Args: one or more manifests; stdout: the entries still to release
function not_released()
{
    local m
    for m in "$@"; do
        local path rest
        while IFS=$'\t' read -r path rest; do
            if ! lfs hsm_state "$path" 2>/dev/null | grep -q released; then
                printf '%s\t%s\n' "$path" "$rest"
            fi
        done < "$m"
    done
}

# Echo the manifest entries that are still released: the pending set
# of the restore helpers.
# Args: one or more manifests; stdout: the entries still to restore
function still_released()
{
    local m
    for m in "$@"; do
        local path rest
        while IFS=$'\t' read -r path rest; do
            if lfs hsm_state "$path" 2>/dev/null | grep -q released; then
                printf '%s\t%s\n' "$path" "$rest"
            fi
        done < "$m"
    done
}

# Wait until the set of unarchived entries stops changing: every
# request has either completed or failed, none is in flight anymore.
# The read-only fallback scenario uses this to let the EROFS failures
# settle before requeueing them. Bounded by the archive timeout.
# Args: one or more manifests
function wait_quiesce()
{
    local deadline=$(( $(date +%s) + STANFORD_ARCHIVE_TIMEOUT ))
    local prev=""

    while :; do
        local cur=$(not_archived "$@" | sort | md5sum)
        if [[ "$cur" == "$prev" ]]; then
            return 0
        fi
        prev="$cur"
        if (( $(date +%s) >= deadline )); then
            error "use case: archive requests did not settle"
        fi
        sleep 15
    done
}
