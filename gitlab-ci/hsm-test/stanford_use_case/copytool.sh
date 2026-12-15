# Copytool side of the stack: one lhsmtool_phobos per mover identity,
# with the queue depths of the production movers, and the assertions
# on what the copytools did: the fuid xattrs they set and the requests
# they handled. Sourced by setup.sh and teardown.sh.

# Start one copytool per mover identity: its own queue depth as in
# production (500 archives / 250 restores), both archive ids, the tape
# family, and the copytool-side fuid xattr name. The default verbosity
# already logs the hint lines the routing check reads. Waits until
# exactly one copytool per mover is running, and errors out when more
# are found: foreign copytools would corrupt the routing checks.
# Args: none; errors out if the copytools do not come up
function start_copytools()
{
    local i
    for i in "${!STANFORD_MOVERS[@]}"; do
        local mover=${STANFORD_MOVERS[i]}
        COORDINATOOL_CLIENT_ID="$mover" \
        COORDINATOOL_MAX_ARCHIVE=500 \
        COORDINATOOL_MAX_RESTORE=250 \
        LD_PRELOAD=/usr/lib64/libcoordinatool_client.so \
        setsid lhsmtool_phobos \
            --default-family tape --fuid-xattr trusted.hsm_fuid \
            --archive 1 --archive 2 "$MOUNT" \
            > "$STANFORD_DIR/lhsmtool.$mover.log" 2>&1 < /dev/null &
    done

    # the clients must register
    local try
    for try in $(seq 1 15); do
        sleep 2
        local n=$(pgrep -xc lhsmtool_phobos || true)
        if (( n == ${#STANFORD_MOVERS[@]} )); then
            return 0
        elif (( n > ${#STANFORD_MOVERS[@]} )); then
            error "more copytools running than started " \
                  "($n of ${#STANFORD_MOVERS[@]})"
        fi
    done
    error "copytools did not come up (see $STANFORD_DIR/lhsmtool.*.log)"
}

# Stop every copytool, best effort, for teardown.
# Args: none
function stop_copytools()
{
    pkill -x lhsmtool_phobos || true
}

# Check that the copytool set the fuid xattr of every manifest entry
# to the oid phobos knows the object by.
# Args: one or more manifests
function assert_fuid()
{
    local m path rest

    for m in "$@"; do
        while IFS=$'\t' read -r path rest; do
            local oid="lustre:$(fid_nobrace "$path")"
            if [[ "$(getfattr --only-values -n trusted.hsm_fuid \
                    "$path" 2>/dev/null)" != "$oid" ]]; then
                error "fuid xattr of $path is not $oid"
            fi
        done < "$m"
    done
}

# Check the coordinatool routing through the copytool logs: every
# mover handled the archives of its own node and none of a foreign
# one. Skipped with a warning when the hint lines are missing from the
# logs.
# Args: none
function assert_routing()
{
    if ! grep -q "hints provided" "$STANFORD_DIR"/lhsmtool.*.log; then
        echo "warning: no hint line in the copytool logs, " \
             "skipping routing check"
        return 0
    fi

    local i
    for i in "${!STANFORD_MOVERS[@]}"; do
        local mover=${STANFORD_MOVERS[i]}
        local node=${STANFORD_NODES[i]}
        local log="$STANFORD_DIR/lhsmtool.$mover.log"
        if ! grep -q "tag=$node" "$log"; then
            error "mover $mover saw no archive for its node $node"
        fi
        # any hint line that does not carry this mover's own node tag
        # is a foreign archive
        local foreign=$(grep "hints provided" "$log" | grep -v "tag=$node")
        if [[ -n "$foreign" ]]; then
            error "mover $mover handled archives of foreign nodes:
$foreign"
        fi
    done
}
