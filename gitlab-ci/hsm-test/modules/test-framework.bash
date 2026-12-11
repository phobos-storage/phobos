function create_file()
{
    local file=$(mktemp -p .)
    local stripe_opts=""
    local stripe_count
    local size

    while getopts "S:c:" arg; do
        case "$arg" in
            S)
                size=$OPTARG
                ;;
            c)
                stripe_count=$OPTARG
                ;;
        esac
    done

    if [[ -n "$size" ]]; then
        dd if=/dev/urandom of="$file" bs="$size" count=1 >/dev/null 2>&1
    fi

    if [[ -n "$stripe_count" ]]; then
        lfs migrate -c $stripe_count "$file"
    fi

    # if [[ -n "$stripe_opts" ]]; then
    # fi

    trap_add "rm $file"
    echo "$file"
}

function trap_add()
{
    TRAPS+=("$@")
}

function add_test()
{
    TESTS+=("$@")
}

function setup()
{
    export subdir=$(mktemp -dp "$MOUNT")
    trap_add "rm -r $subdir"

    cd "$subdir"
}

function cleanup()
{
    # Save test rc
    local rc=$?
    set +e

    for tr in "${TRAPS[@]}"; do
        $tr
    done

    return $rc
}

function get_node()
{
    if is_mdt "$1" || is_ost "$1" || is_mgs "$1"; then
        eval "declare -A conf=${SERVERS[$1]}"
        echo ${conf[host]}
    else
        echo "$1"
    fi
}

function do_node()
{
    local node=$(get_node "$1")

    shift

    sudo ssh "$node" "${@@Q}"
}

function fid_nobrace()
{
    lfs path2fid "$1" | sed "s/\[\(.*\)\]/\1/"
}

function add_event_watch()
{
    echo "Registering events from $FIFO in $EVENTS"
    truncate -s 0 "$EVENTS"
    (cat "$FIFO" > "$EVENTS") &
}

function wait_for_event()
{
    local fid=$(fid_nobrace "$2")

    wait_for_event_fid "$1" "$fid"
}

function wait_for_event_fid()
{
    local event="$1"
    local fid="$2"
    local count=0

    while ! grep -B 1 -a "$fid" "$EVENTS" | grep -a "$event"
    do
        sleep 0.1
        ((++count))
        if ((count > 50))
        then
            cat "$EVENTS"
            error "Event $event not found after 5s for $fid"
        fi
    done
}

function run_tests()
{
    local timefile=$(mktemp)
    local fail=0
    local tests

    if [[ -z "$1"  ]]; then
        tests="${TESTS[@]}"
    else
        tests="$@"
    fi

    for t in $tests; do
        (
           declare -a TRAPS
           trap cleanup EXIT

           set -e
           date +%s > "$timefile"
           setup
           "$t"
        )
        local rc=$?
        local end=$(date +%s)
        local duration=$(( end - $(cat "$timefile") ))

        if (( rc == 0 )); then
            echo "$t ✔ (${duration}s)"
        else
            echo "$t ✖ (${duration}s)"
            fail=1
        fi
    done

    rm "$timefile"
    return $fail
}
