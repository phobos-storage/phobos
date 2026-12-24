function wait_archive()
{
    local file="$1"
    local n_try=20
    local current=0

    while ! lfs hsm_state "$file" | grep archived >/dev/null; do
        if (( current++ == n_try )); then
            local mdt=mdt$(lfs getstripe -m "$file")
            local fid=$(fid_nobrace "$file")

            do_node $mdt lctl get_param mdt.*.hsm.actions |
                grep "$fid" || true
            lfs hsm_state "$file" || true
            error "File not archived after $((n_try / 2))s"
        fi
        sleep .5
    done
}

function wait_restore()
{
    local file="$1"
    local n_try=20
    local current=0

    while lfs hsm_state "$file" | grep released >/dev/null; do
        if (( current++ == n_try )); then
            lfs hsm_state "$file" || true
            error "File not restored after $((n_try / 2))s"
        fi
        sleep .5
    done
}

function assert_released()
{
    lfs hsm_state "$1" | grep released >/dev/null ||
        error "File not released"
}

function setup_phobos()
{
    do_node $PHOBOS sudo -u postgres \
        phobos_db setup_db -s -p phobos -u phobos -d phobos
    do_node $COORDINATOOL systemctl start coordinatool-phobos@mnt-lustre
    do_node $PHOBOS systemctl start phobosd
    do_node $COPYTOOLS systemctl start lhsmtool_phobos@mnt-lustre
    export dir="$(do_node $PHOBOS mktemp -d)"
    do_node $PHOBOS phobos dir add $dir
    do_node $PHOBOS phobos dir format --unlock $dir
}

function cleanup_phobos()
{
    do_node $COPYTOOLS systemctl stop lhsmtool_phobos@mnt-lustre
    do_node $COORDINATOOL systemctl stop coordinatool-phobos@mnt-lustre
    do_node $PHOBOS systemctl stop phobosd
    do_node $PHOBOS sudo -u postgres phobos_db drop_db -d phobos -u phobos
    if [[ -n "$dir" ]]; then
        do_node $PHOBOS rm -rf $dir
    fi
}

function archive_release_restore()
{
    trap_add "cleanup_phobos"
    setup_phobos

    local file=$(create_file -S 4K)

    cp "$file" tmp

    lfs hsm_archive "$file"
    wait_archive "$file"
    local fid="$(lfs path2fid "$file" | tr -d '[]')"
    local output="$(do_node $PHOBOS phobos object list)"
    echo "$output" | grep "lustre:$fid" ||
        error "Should have found lustre:$fid, got $output"

    lfs hsm_release "$file"
    assert_released "$file"

    lfs hsm_restore "$file"
    wait_restore "$file"

    diff "$file" tmp
}

function archive_release_remove()
{
    trap_add "cleanup_phobos"
    setup_phobos

    local file=$(create_file -S 4K)

    cp "$file" tmp

    lfs hsm_archive "$file"
    wait_archive "$file"
    local fid="$(lfs path2fid "$file" | tr -d '[]')"
    local output="$(do_node $PHOBOS phobos object list)"
    echo "$output" | grep "lustre:$fid" ||
        error "Should have found lustre:$fid, got $output"

    lfs hsm_release "$file"
    assert_released "$file"

    cat "$file" > /dev/null
    lfs hsm_remove "$file"
    sleep 1
    output="$(do_node $PHOBOS phobos object list)"
    ! echo "$output" | grep "lustre:$fid" ||
        error "Shouldn't have found lustre:$fid in alive"
    output="$(do_node $PHOBOS phobos object list --deprecated)"
    echo "$output" | grep "lustre:$fid" ||
        error "Should have found lustre:$fid in deprecated, got $output"
}

add_test archive_release_restore
add_test archive_release_remove
