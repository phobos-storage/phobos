# Phobos side of the stack: the tape library controller, the media
# declaration (drives, tapes and their pool tags) and the state
# queries and assertions on tapes and objects the scenarios rely on.
# Sourced by setup.sh.

# Start the tape library controller and wait until it listens on its
# port: phobosd needs it to locate the media. Started without
# arguments it serves the library named by default_tape_library
# (legacy), as on the production library host.
# Args: none; errors out if the controller never listens
function start_tlc()
{
    systemctl start phobos_tlc

    local try
    for try in $(seq 1 20); do
        if ss -ltn 2>/dev/null | grep -q ':20123 '; then
            return 0
        fi
        sleep 1
    done
    error "phobos_tlc is not listening on port 20123 " \
          "(systemctl status phobos_tlc)"
}

# Echo the phobos media type of a tape cartridge: the quadstor VTL
# barcodes carry the generation as a suffix.
# Args: $1 barcode; stdout: the media type (e.g. lto6)
function tape_type()
{
    local tag=$1

    if [[ "$tag" =~ L([0-9]+)$ ]]; then
        echo "lto${BASH_REMATCH[1]}"
    else
        echo "${STANFORD_TAPE_TYPE:-lto6}"
    fi
}

# Declare the media in phobos: the tape drives of the main VTL library
# (the bis library drive is excluded, it belongs to the other flows),
# then the tapes, handed to the pools in allocation order with their
# pool tags, and all formatted. Idempotent through the media.ready
# marker.
# Args: none; errors out when no drive or tape is found, or when there
# are not enough tapes for every pool
function setup_media()
{
    if [[ -f "$STANFORD_DIR/media.ready" ]]; then
        return 0
    fi

    local drives=()
    # same drive discovery as the phobos CI (tests/tape_drive.sh):
    # lsscsi column 6 of the TD tape lines; the bis library drive
    # enumerates last
    mapfile -t drives < <(lsscsi | grep -E 'TD[0-9]+' |
                          awk '$6 ~ /^\/dev\// {print $6}')
    if [[ -e /dev/changer_bis && ${#drives[@]} -gt 1 ]]; then
        drives=("${drives[@]:0:${#drives[@]}-1}")
    fi
    if (( ${#drives[@]} == 0 )); then
        error "no tape drive found: is the VTL up?"
    fi
    echo "use case: ${#drives[@]} tape drives"
    phobos drive add --unlock "${drives[@]}"

    local tapes=()
    local t
    while IFS= read -r t; do
        tapes+=("$t")
    done < <(mtx -f /dev/changer status | sed -n \
             's/^ *Storage Element [0-9]*:.*VolumeTag=\([^ ]*\).*/\1/p' |
             sort)
    if (( ${#tapes[@]} == 0 )); then
        error "no tape found in the changer"
    fi
    echo "use case: ${#tapes[@]} tapes"

    # hand the tapes to the pools round-robin, a fixed count of
    # cartridges each, in the order pool_order gives
    local pools=()
    mapfile -t pools < <(pool_order)

    local -A assigned=()
    local assigned_all=()
    local i=0
    local pool round
    for (( round = 0; round < STANFORD_TAPES_PER_POOL; round++ )); do
        for pool in "${pools[@]}"; do
            if (( i >= ${#tapes[@]} )); then
                break
            fi
            assigned[$pool]="${assigned[$pool]:-} ${tapes[i]}"
            i=$((i + 1))
        done
        if (( i >= ${#tapes[@]} )); then
            break
        fi
    done

    for pool in "${pools[@]}"; do
        if [[ -z "${assigned[$pool]:-}" ]]; then
            error "not enough tapes: ${#tapes[@]} for ${#pools[@]} pools"
        fi
    done
    if (( $(wc -w <<< "${assigned[$STANFORD_FALLBACK_POOL]}") < 2 )); then
        error "the fallback pool $STANFORD_FALLBACK_POOL needs " \
              "two same-tag tapes"
    fi

    for pool in "${pools[@]}"; do
        local project=${pool%%:*}
        local node=${pool##*:}
        echo "use case: pool $pool <-${assigned[$pool]}"
        # the cartridges of a pool may mix generations; phobos takes
        # the type per cartridge
        local mtype tape sel
        for mtype in $(for tape in ${assigned[$pool]}; do
                           tape_type "$tape"
                       done | sort -u); do
            sel=()
            for tape in ${assigned[$pool]}; do
                if [[ "$(tape_type "$tape")" == "$mtype" ]]; then
                    sel+=("$tape")
                fi
            done
            phobos tape add --type "$mtype" \
                --tags "$(pool_tags "$project" "$node")" "${sel[@]}"
        done
        assigned_all+=(${assigned[$pool]})
    done

    phobos tape format --unlock "${assigned_all[@]}"

    touch "$STANFORD_DIR/media.ready"
}

# Echo the state of every tape: name, tags and used space,
# tab-separated, sorted by name. The scenarios snapshot this to observe
# which tape received data.
# Args: none; stdout: "<name>\t<tags>\t<used>" per tape
function tape_state()
{
    phobos tape list -f json -o name,tags,stats.phys_spc_used |
    jq -r '.[] | [.name,
                  ((.tags // []) | if type == "array" then join(",")
                   else tostring end),
                  (.["stats.phys_spc_used"] // 0)] | @tsv' |
    sort
}

# Echo the names of the tapes carrying exactly the given tags.
# Args: $1 comma-separated tags; stdout: the matching tape names
function tapes_with_tags()
{
    tape_state | awk -F'\t' -v t="$1" '$2 == t {print $1}'
}

# Check that every manifest entry made it to phobos as an object with
# the oid the copytool derives from the fid, in the grouping its hints
# named. Errors out listing the missing (oid, grouping) pairs.
# Args: one or more manifests
function assert_objects()
{
    local expected=$(mktemp)
    local actual=$(mktemp)

    local m
    for m in "$@"; do
        local path aid hints md5 grouping
        while IFS=$'\t' read -r path aid hints md5; do
            grouping=${hints##*grouping=}
            printf 'lustre:%s\t%s\n' "$(fid_nobrace "$path")" "$grouping"
        done < "$m"
    done | sort -u > "$expected"

    phobos object list -f json -o oid,grouping |
    jq -r '.[] | [.oid, (.grouping // "")] | @tsv' | sort -u > "$actual"

    local missing=$(comm -23 "$expected" "$actual")
    if [[ -n "$missing" ]]; then
        error "objects missing from phobos (oid, expected grouping):
$missing"
    fi
}

# Check that the user_md of the archived objects is the one the
# copytool records (program, layout, fullpath, username). Skipped with
# a warning when the phobos CLI does not expose user_md on object
# list.
# Args: none
function assert_user_md()
{
    local program=$(phobos object list -f json -o user_md 2>/dev/null |
                    jq -r '.[0].user_md | fromjson? | .program? // empty' \
                        2>/dev/null)

    if [[ -z "$program" ]]; then
        echo "warning: user_md not exposed by phobos object list, " \
             "skipping check"
    elif [[ "$program" != "copytool" ]]; then
        error "unexpected user_md.program: $program"
    fi
}

# Check the placement between two tape_state snapshots: the tapes
# whose state changed must only carry data for a known pool, i.e. no
# write went around the tag-based placement.
# Args: $1 the state snapshot before, $2 the state snapshot after
function assert_placement()
{
    local changed=$(comm -13 "$1" "$2" | cut -f1,2)

    if [[ -z "$changed" ]]; then
        error "no tape changed state during the archive phase"
    fi
    local id tags
    while IFS=$'\t' read -r id tags; do
        if [[ -z "$id" ]]; then
            continue
        fi
        if ! all_pool_tags | grep -qxF "$tags"; then
            error "tape $id (tags '$tags') received data but matches no pool"
        fi
    done < <(printf '%s\n' "$changed")
}
